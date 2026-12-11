#include "support/test.hpp"

#include <common/io/read_source_file.hpp>
#include <common/io/source_manager.hpp>

#include <filesystem>
#include <fstream>

namespace {

int test_source_manager() {
  using namespace common::io;
  cherry_test::counter c;
  cherry_test::active = &c;

  const auto dir = std::filesystem::temp_directory_path() / "cherry-io-test";
  std::filesystem::create_directories(dir);
  const auto file = dir / "hello.pit";
  {
    std::ofstream out(file, std::ios::binary);
    out << "fn main(): void {}";
  }

  source_manager sm;
  auto id = sm.add_source(file);
  CHERRY_CHECK(id.has_value());
  if (id) {
    const auto info = sm.get_source(*id);
    CHERRY_CHECK(info.text == "fn main(): void {}");
    CHERRY_CHECK(!info.path.empty());
    const auto again = sm.add_source(file);
    CHERRY_CHECK(again.has_value() && *again == *id);
  }

  const auto missing = sm.add_source(dir / "nope.pit");
  CHERRY_CHECK(!missing.has_value());

  const auto bad = sm.get_source(424242u);
  CHERRY_CHECK(bad.text.empty());

  std::error_code ec;
  std::filesystem::remove_all(dir, ec);

  return cherry_test::report("io-source-manager");
}

int test_read_source_file() {
  using namespace common::io;
  cherry_test::counter c;
  cherry_test::active = &c;

  const auto dir = std::filesystem::temp_directory_path() / "cherry-io-read";
  std::filesystem::create_directories(dir);
  const auto file = dir / "data.txt";
  {
    std::ofstream out(file, std::ios::binary);
    out << "abc";
  }

  const auto missing_size = source_file_size(dir / "missing.txt");
  CHERRY_CHECK(!missing_size.has_value());

  char buf[8] = {};
  const auto read = read_source_file(file, {buf, 3});
  CHERRY_CHECK(read.has_value());
  if (read)
    CHERRY_CHECK(*read == 3);

  // A short read (buffer larger than the file) is an error, never a
  // silently truncated source.
  const auto short_read = read_source_file(file, {buf, 8});
  CHERRY_CHECK(!short_read.has_value());

  const auto bad = read_source_file(dir / "missing.txt", {buf, 8});
  CHERRY_CHECK(!bad.has_value());

  // Directories cannot be read as sources.
  const auto dir_read = read_source_file(dir, {buf, 8});
  CHERRY_CHECK(!dir_read.has_value());

  std::error_code ec;
  std::filesystem::remove_all(dir, ec);

  return cherry_test::report("io-read-file");
}

} // namespace

int main() {
  int failures = 0;
  failures += test_source_manager();
  failures += test_read_source_file();
  return failures == 0 ? 0 : 1;
}
