#include <algorithm>
#include <filesystem>
#include <orchard/config.hpp>
#include <orchard/dot/base/diagnostic.hpp>
#include <orchard/project/project.hpp>
#include <system_error>

namespace orchard {

namespace {

using pcode = project_error::code;

project_error fail(pcode kind, std::string message) {
  return project_error{kind, std::move(message)};
}

std::filesystem::path absolute_norm(const std::filesystem::path &p) {
  std::error_code ec;
  auto abs = std::filesystem::absolute(p, ec);
  return ec ? p.lexically_normal() : abs.lexically_normal();
}

// Component-wise `base` prefix test on lexically normal paths.
bool contained_in(const std::filesystem::path &path,
                  const std::filesystem::path &base) {
  auto pit = path.begin();
  for (auto bit = base.begin(); bit != base.end(); ++bit, ++pit) {
    if (pit == path.end() || *pit != *bit)
      return false;
  }
  return true;
}

} // namespace

std::expected<void, project_error> project::scan() {
  // Reset all state first: a failed rescan must not leave stale results.
  _scanned = false;
  _modules.clear();
  _manifest = project_manifest{};
  _manifest_path.clear();
  _map = dot::source_map{};

  if (!std::filesystem::exists(_root) ||
      !std::filesystem::is_directory(_root))
    return std::unexpected(fail(pcode::invalid_root_path,
                                _root.string() +
                                    ": error: invalid root path (not an "
                                    "existing directory)"));

  const auto manifest_res = _find_build_manifest();
  if (!manifest_res)
    return std::unexpected(manifest_res.error());
  _manifest_path = manifest_res.value();

  auto doc = dot::load_path(_map, _manifest_path.string());
  if (!doc)
    return std::unexpected(fail(pcode::manifest_parse_error,
                                dot::render(doc.error(), _map)));

  auto model = from_value(dot::tag<project_manifest>{}, *doc);
  if (!model)
    return std::unexpected(fail(pcode::manifest_invalid,
                                dot::render(model.error(), _map)));
  _manifest = std::move(*model);

  const file_path src_dir = _root / _manifest.source_dir;
  if (!contained_in(absolute_norm(src_dir), absolute_norm(_root)))
    return std::unexpected(fail(pcode::manifest_invalid,
                                _manifest_path.string() +
                                    ": error: source_dir '" +
                                    _manifest.source_dir +
                                    "' escapes the project root"));

  std::error_code ec;
  if (!std::filesystem::exists(src_dir, ec) ||
      !std::filesystem::is_directory(src_dir, ec))
    return std::unexpected(fail(pcode::src_directory_not_found,
                                src_dir.string() +
                                    ": error: source directory not found"));

  _modules.clear();
  module top;
  top.name = _manifest.project;

  std::error_code iter_ec;
  std::filesystem::recursive_directory_iterator it(src_dir, iter_ec);
  if (iter_ec)
    return std::unexpected(fail(pcode::src_directory_not_found,
                                src_dir.string() +
                                    ": error: cannot read source directory"));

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

  const file_path entry_norm = entry_path();
  if (!contained_in(absolute_norm(entry_norm), absolute_norm(src_dir)))
    return std::unexpected(fail(
        pcode::manifest_invalid,
        _manifest_path.string() + ": error: entry '" + _manifest.entry +
            "' escapes source_dir"));
  std::error_code entry_ec;
  if (!std::filesystem::is_regular_file(entry_norm, entry_ec))
    return std::unexpected(fail(pcode::entry_not_found,
                                entry_norm.string() +
                                    ": error: entry is not an existing "
                                    "regular file"));

  _modules.push_back(std::move(top));
  _scanned = true;
  return {};
}

std::expected<project::file_path, project_error>
project::_find_build_manifest() const {
  std::error_code ec;
  std::filesystem::directory_iterator it(_root, ec);
  if (ec)
    return std::unexpected(fail(pcode::invalid_root_path,
                                _root.string() +
                                    ": error: invalid root path"));

  for (const auto &entry : it) {
    if (!entry.is_regular_file())
      continue;

    const auto &path = entry.path();
    if (path.stem().string() != config::project_manifest_filename)
      continue;

    if (path.extension() == ".orchard")
      return path;
  }

  return std::unexpected(
      fail(pcode::manifest_not_found,
           _root.string() + ": error: no build.orchard manifest found"));
}

} // namespace orchard
