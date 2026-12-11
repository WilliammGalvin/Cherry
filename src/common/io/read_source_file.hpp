#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <fstream>
#include <ios>
#include <span>
#include <system_error>

namespace common::io {

enum class source_read_error {
  file_not_found,
  failed_to_open_file,
  failed_to_read_file,
};

inline std::expected<std::uintmax_t, source_read_error>
source_file_size(const std::filesystem::path &path) {
  std::error_code ec;
  auto size = std::filesystem::file_size(path, ec);
  if (ec == std::errc::no_such_file_or_directory)
    return std::unexpected(source_read_error::file_not_found);

  if (ec)
    return std::unexpected(source_read_error::failed_to_read_file);

  return size;
};

inline std::expected<std::size_t, source_read_error>
read_source_file(const std::filesystem::path &path, std::span<char> out) {
  std::ifstream in(path, std::ios::binary);
  if (!in)
    return std::unexpected(source_read_error::failed_to_open_file);

  // Fill the whole span: a short read means the file shrank (or could not
  // be fully read) after sizing, and the caller must not mistake a
  // truncated prefix for the full source.
  std::size_t total = 0;
  while (total < out.size()) {
    in.read(out.data() + total,
            static_cast<std::streamsize>(out.size() - total));
    total += static_cast<std::size_t>(in.gcount());
    if (in.bad() || (in.fail() && !in.eof()))
      return std::unexpected(source_read_error::failed_to_read_file);
    if (in.eof())
      break;
  }
  if (total != out.size())
    return std::unexpected(source_read_error::failed_to_read_file);

  return total;
}

} // namespace common::io
