#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <string_view>
#include <orchard/config.hpp>
#include <orchard/dot/base/diagnostic.hpp>
#include <orchard/project/project.hpp>
#include <system_error>

#include "build_schema_embedded.hpp"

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

// Canonicalize `p` resolving symlinks in every existing component
// (weakly_canonical, so a not-yet-existing tail under a symlinked parent
// still resolves through the link), plus a final-component symlink even
// when its target does not exist (which weakly_canonical leaves lexical).
// Symlinks resolving back inside the base stay allowed. Returns nullopt
// on resolution failure (loops, unreadable links); callers fail closed.
std::optional<std::filesystem::path>
resolve_path(const std::filesystem::path &p) {
  std::error_code ec;
  auto current = std::filesystem::absolute(p, ec);
  if (ec)
    return std::nullopt;
  bool settled = false;
  for (int hops = 0; hops < 40; ++hops) {
    ec.clear();
    const auto st = std::filesystem::symlink_status(current, ec);
    if (ec || st.type() != std::filesystem::file_type::symlink) {
      settled = true;
      break;
    }
    auto target = std::filesystem::read_symlink(current, ec);
    if (ec)
      return std::nullopt;
    current =
        target.is_absolute() ? target : current.parent_path() / target;
  }
  if (!settled)
    return std::nullopt;
  ec.clear();
  auto resolved = std::filesystem::weakly_canonical(current, ec);
  if (ec)
    return std::nullopt;
  return resolved.lexically_normal();
}

std::optional<std::filesystem::path>
canonical_existing(const std::filesystem::path &p) {
  std::error_code ec;
  auto canon = std::filesystem::canonical(p, ec);
  if (ec)
    return std::nullopt;
  return canon;
}

// Schema-validation and model-conversion failures mean the manifest content
// is invalid; lexer/parser/directive-resolution failures mean it could not
// be loaded at all.
bool is_content_error(dot::diag_code code) {
  switch (code) {
  case dot::diag_code::type_mismatch:
  case dot::diag_code::missing_key:
  case dot::diag_code::unknown_key:
  case dot::diag_code::out_of_range:
  case dot::diag_code::not_one_of:
  case dot::diag_code::duplicate_item:
    return true;
  default:
    return false;
  }
}

} // namespace

std::expected<void, project_error> project::scan() {
  // Reset all state first: a failed rescan must not leave stale results.
  _scanned = false;
  _modules.clear();
  _manifest = project_manifest{};
  _manifest_path.clear();
  _map = dot::source_map{};
  _last_error_detail.clear();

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

  // Rendered pipeline diagnostics land in both _last_error_detail and the
  // returned project_error message; the CLI prints the message once.
  auto fail_diag = [&](pcode kind, const dot::diagnostics &diags)
      -> std::expected<void, project_error> {
    _last_error_detail = dot::render_all(diags, _map);
    return std::unexpected(fail(kind, _last_error_detail));
  };

  // The manifest schema is owned by the tool and embedded at configure
  // time (see build.schema.orchard): manifests opt in with `@orchard`
  // instead of shipping a sibling build.schema.orchard per project.
  auto schema_res = dot::parse_schema(_map, "<orchard:build-schema>",
                                      std::string(project_schema::kText));
  if (!schema_res)
    return fail_diag(pcode::manifest_invalid, schema_res.error());

  dot::custom_directive_resolver resolve =
      [&](std::string_view tag, const dot::file_path & /*document*/)
      -> std::expected<std::optional<dot::schema>, dot::diagnostics> {
    if (tag == "orchard")
      return *schema_res;
    return std::nullopt;
  };

  auto model =
      dot::load_model_all<project_manifest>(_map, _manifest_path, resolve);
  if (!model) {
    const dot::diagnostics &diags = model.error();
    bool content = !diags.empty();
    for (const auto &diag : diags)
      content = content && is_content_error(diag.code);
    return fail_diag(content ? pcode::manifest_invalid
                             : pcode::manifest_parse_error,
                     diags);
  }
  if (!model->warnings.empty()) {
    const std::string text = dot::render_all(model->warnings, _map);
    std::fputs(text.c_str(), stderr);
  }
  _manifest = std::move(model->model);

  const file_path src_dir = _root / _manifest.source_dir;
  if (!contained_in(absolute_norm(src_dir), absolute_norm(_root)))
    return std::unexpected(fail(pcode::manifest_invalid,
                                _manifest_path.string() +
                                    ": error: source_dir '" +
                                    _manifest.source_dir +
                                    "' escapes the project root"));

  // Lexical containment cannot see symlinks: resolve existing components
  // so a symlinked src/ (or source_dir under a symlinked parent) that
  // escapes the canonical root is rejected, while links staying inside
  // the root keep working.
  const auto canon_root = canonical_existing(_root);
  if (!canon_root)
    return std::unexpected(fail(pcode::invalid_root_path,
                                _root.string() +
                                    ": error: invalid root path (cannot "
                                    "resolve project root)"));
  const auto canon_src = resolve_path(src_dir);
  if (!canon_src || !contained_in(*canon_src, *canon_root))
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

  // The entry must stay inside source_dir after symlink resolution too
  // (a symlinked entry file, or one reached through a symlinked parent,
  // must not pull an outside file into the program).
  const file_path entry_norm = entry_path();
  if (!contained_in(absolute_norm(entry_norm), absolute_norm(src_dir)))
    return std::unexpected(fail(
        pcode::manifest_invalid,
        _manifest_path.string() + ": error: entry '" + _manifest.entry +
            "' escapes source_dir"));
  const auto canon_entry = resolve_path(entry_norm);
  if (!canon_entry || !contained_in(*canon_entry, *canon_src))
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

  _modules.clear();
  project_module top;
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
    // A collected .pit symlink must also resolve inside source_dir.
    const auto canon_file = resolve_path(entry.path());
    if (!canon_file || !contained_in(*canon_file, *canon_src))
      return std::unexpected(
          fail(pcode::manifest_invalid,
               entry.path().string() +
                   ": error: source file escapes source_dir"));
    source_file file;
    file.path = entry.path();
    file.type = source_file_type::pit;
    top.files.push_back(std::move(file));
  }

  std::ranges::sort(top.files, [](const source_file &a, const source_file &b) {
    return a.path.string() < b.path.string();
  });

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
