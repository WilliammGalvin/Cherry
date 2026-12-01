#pragma once

#include <orchard/project/source_file.hpp>
#include <string>
#include <vector>

namespace orchard {

struct module {
  std::string name;
  std::vector<source_file> files;
};

} // namespace orchard
