#pragma once

#include <orchard/dot/model/convert.hpp>
#include <filesystem>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace orchard {

struct project_manifest {
  std::string project;
  std::string version{"0.0.1"};
  std::vector<std::string> authors;
  std::string source_dir{"src"};
  std::string entry;
};

namespace detail {

// True when `p` (already lexically normalized) climbs out of its base:
// absolute, or starting with a `..` component.
inline bool escapes_root(const std::filesystem::path &p) {
  if (p.is_absolute())
    return true;
  for (const auto &part : p) {
    if (part == "..")
      return true;
    break;
  }
  return false;
}

inline dot::source_span value_span(const dot::value &v, std::string_view key) {
  if (const auto *tbl = v.as_table(); tbl != nullptr) {
    if (const auto *val = tbl->get(key); val != nullptr)
      return val->span();
  }
  return v.span();
}

inline bool valid_project_name(std::string_view name) {
  if (name.empty() || name == "." || name == "..")
    return false;
  if (name.find('/') != std::string_view::npos ||
      name.find('\\') != std::string_view::npos)
    return false;
  const std::filesystem::path p(name);
  return !p.is_absolute() && !p.has_parent_path() &&
         p.filename().string() == name;
}

inline bool valid_relative_path(std::string_view text) {
  if (text.empty())
    return false;
  return !escapes_root(std::filesystem::path(text).lexically_normal());
}

inline void read_manifest_fields(dot::table_reader &reader,
                                 project_manifest &m) {
  reader.allow_unknown();
  reader.required("project", m.project);
  reader.optional("version", m.version);
  reader.optional("source_dir", m.source_dir);
  reader.required("entry", m.entry);

  std::string author_single;
  std::vector<std::string> authors_list;
  reader.optional("author", author_single);
  reader.optional("authors", authors_list);
  if (!author_single.empty())
    m.authors.push_back(std::move(author_single));
  m.authors.insert(m.authors.end(),
                   std::make_move_iterator(authors_list.begin()),
                   std::make_move_iterator(authors_list.end()));
}

// Scalar validation: the dotorchard reader and the @orchard schema check
// presence, type, and length only, so reject escaping/pathological values
// here, at their source spans. Shared by from_value/from_value_all.
inline std::optional<dot::diagnostic>
validate_manifest(const project_manifest &ok, const dot::value &v) {
  if (!valid_project_name(ok.project)) {
    return dot::make_error(
        dot::diag_code::out_of_range, value_span(v, "project"),
        "invalid project name '" + ok.project +
            "': must be a non-empty single path component (no '/', '\\', "
            "'.' or '..')");
  }
  if (!valid_relative_path(ok.source_dir)) {
    return dot::make_error(
        dot::diag_code::out_of_range, value_span(v, "source_dir"),
        "invalid source_dir '" + ok.source_dir +
            "': must be a non-empty relative path contained in the "
            "project root");
  }
  if (!valid_relative_path(ok.entry) ||
      std::filesystem::path(ok.entry).lexically_normal() == ".") {
    return dot::make_error(
        dot::diag_code::out_of_range, value_span(v, "entry"),
        "invalid entry '" + ok.entry +
            "': must be a non-empty relative path inside source_dir");
  }
  return std::nullopt;
}

} // namespace detail

inline dot::convert_result<project_manifest>
from_value(dot::tag<project_manifest>, const dot::value &v) {
  project_manifest m;
  dot::table_reader reader(v);
  detail::read_manifest_fields(reader, m);
  auto result = reader.finish(std::move(m));
  if (!result)
    return std::unexpected(std::move(result.error()));
  if (auto diag = detail::validate_manifest(*result, v))
    return std::unexpected(std::move(*diag));
  return std::move(*result);
}

inline dot::convert_result_all<project_manifest>
from_value_all(dot::tag<project_manifest>, const dot::value &v) {
  project_manifest m;
  dot::table_reader reader(v);
  detail::read_manifest_fields(reader, m);
  auto result = reader.finish_all(std::move(m));
  if (!result)
    return std::unexpected(std::move(result.error()));
  if (auto diag = detail::validate_manifest(*result, v))
    return std::unexpected(dot::diagnostics{std::move(*diag)});
  return std::move(*result);
}

} // namespace orchard
