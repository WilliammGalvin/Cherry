#pragma once

#include <orchard/dot/model/convert.hpp>
#include <string>
#include <vector>

namespace orchard {

struct project_manifest {
  std::string project;
  std::string version{"0.0.1"};
  std::vector<std::string> authors;
  std::string source_dir{"src"};
  std::string entry;
};

inline dot::convert_result<project_manifest>
from_value(dot::tag<project_manifest>, const dot::value &v) {
  using dot::from_value;
  using dot::tag;
  project_manifest m;
  dot::table_reader reader(v);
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
    m.authors.push_back(author_single);
  m.authors.insert(m.authors.end(), authors_list.begin(), authors_list.end());

  auto result = reader.finish(std::move(m));
  if (!result)
    return std::unexpected(std::move(result.error()));
  return std::move(*result);
}

} // namespace orchard
