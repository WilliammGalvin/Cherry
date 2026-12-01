#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace orchard {

enum class source_file_type {
  unknown,
  pit,
  orchard,
};

struct source_file {
  std::filesystem::path path;
  source_file_type type{source_file_type::unknown};
};

} // namespace orchard
