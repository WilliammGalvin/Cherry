#include "support/test.hpp"

#include <common/io/import_paths.hpp>
#include <common/io/read_source_file.hpp>
#include <common/io/source_manager.hpp>

#include <filesystem>
#include <fstream>
#include <optional>
#include <span>
#include <string_view>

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

int test_import_paths() {
  using namespace common::io;
  cherry_test::counter c;
  cherry_test::active = &c;

  const auto root =
      std::filesystem::temp_directory_path() / "cherry-io-import";
  std::error_code ec;
  std::filesystem::remove_all(root, ec);
  std::filesystem::create_directories(root);

  const auto touch = [](const std::filesystem::path &path) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    out << "fn x(): void {}\n";
  };

  // Single-segment direct hit in the importing directory itself.
  {
    const auto importer = root / "proj" / "src" / "main_dir";
    const auto expected = importer / "local.pit";
    touch(expected);
    const std::string_view segs[] = {"local"};
    const auto found = find_import_file(importer, segs, std::nullopt);
    CHERRY_CHECK(found.has_value());
    if (found)
      CHERRY_CHECK(*found == expected);
  }

  // Multi-segment direct hit: a/b/c -> a/b/c.pit.
  {
    const auto importer = root / "proj" / "src";
    const auto expected = importer / "pkg" / "sub" / "mod.pit";
    touch(expected);
    const std::string_view segs[] = {"pkg", "sub", "mod"};
    const auto found = find_import_file(importer, segs, std::nullopt);
    CHERRY_CHECK(found.has_value());
    if (found)
      CHERRY_CHECK(*found == expected);
  }

  // Direct beats nested at the same base.
  {
    const auto importer = root / "both";
    touch(importer / "mod.pit");
    touch(importer / "mod" / "mod.pit");
    const std::string_view segs[] = {"mod"};
    const auto found = find_import_file(importer, segs, std::nullopt);
    CHERRY_CHECK(found.has_value());
    if (found)
      CHERRY_CHECK(*found == importer / "mod.pit");
  }

  // Nested hit: a/b/c -> a/b/c/c.pit when a/b/c.pit is absent.
  {
    const auto importer = root / "nested";
    const auto expected = importer / "a" / "b" / "c" / "c.pit";
    touch(expected);
    const std::string_view segs[] = {"a", "b", "c"};
    const auto found = find_import_file(importer, segs, std::nullopt);
    CHERRY_CHECK(found.has_value());
    if (found)
      CHERRY_CHECK(*found == expected);
  }

  // Ancestor hit: found two levels above the importing directory.
  {
    const auto importer = root / "anc" / "src" / "alloc" / "deep";
    std::filesystem::create_directories(importer);
    const auto expected = root / "anc" / "src" / "shared.pit";
    touch(expected);
    const std::string_view segs[] = {"shared"};
    const auto found = find_import_file(importer, segs, std::nullopt);
    CHERRY_CHECK(found.has_value());
    if (found)
      CHERRY_CHECK(*found == expected);
  }

  // Nearer nested hit shadows a farther direct hit (candidates are
  // tried per base: direct, then nested, before moving outward).
  {
    const auto importer = root / "order" / "inner";
    touch(importer / "thing" / "thing.pit");
    touch(root / "order" / "thing.pit");
    const std::string_view segs[] = {"thing"};
    const auto found = find_import_file(importer, segs, std::nullopt);
    CHERRY_CHECK(found.has_value());
    if (found)
      CHERRY_CHECK(*found == importer / "thing" / "thing.pit");
  }

  // Nearer base shadows std_root; std_root is the last resort.
  {
    const auto std_root = root / "stdroot";
    const auto importer = root / "shadow";
    touch(importer / "mod.pit");
    touch(std_root / "mod.pit");
    touch(std_root / "onlystd" / "thing.pit");
    const std::string_view mod[] = {"mod"};
    const auto near = find_import_file(importer, mod, std_root);
    CHERRY_CHECK(near.has_value());
    if (near)
      CHERRY_CHECK(*near == importer / "mod.pit");
    const std::string_view only[] = {"onlystd", "thing"};
    const auto fallback = find_import_file(importer, only, std_root);
    CHERRY_CHECK(fallback.has_value());
    if (fallback)
      CHERRY_CHECK(*fallback == std_root / "onlystd" / "thing.pit");
  }

  // Empty importer_dir (a bare filename has no parent): only std_root
  // is searched, mirroring the driver.
  {
    const auto std_root = root / "stdroot";
    const std::string_view mod[] = {"mod"};
    const auto found =
        find_import_file(std::filesystem::path{}, mod, std_root);
    CHERRY_CHECK(found.has_value());
    if (found)
      CHERRY_CHECK(*found == std_root / "mod.pit");
    const auto missing =
        find_import_file(std::filesystem::path{}, mod, std::nullopt);
    CHERRY_CHECK(!missing.has_value());
  }

  // Total miss is unexpected, with and without a std_root.
  {
    const auto importer = root / "nowhere";
    std::filesystem::create_directories(importer);
    const std::string_view segs[] = {"missing", "thing"};
    CHERRY_CHECK(
        !find_import_file(importer, segs, std::nullopt).has_value());
    CHERRY_CHECK(
        !find_import_file(importer, segs, root / "stdroot").has_value());
  }

  // A directory named like the candidate is not a regular file.
  {
    const auto importer = root / "gate";
    std::filesystem::create_directories(importer / "blocked.pit");
    const std::string_view segs[] = {"blocked"};
    CHERRY_CHECK(!find_import_file(importer, segs, std::nullopt).has_value());
  }

  // The ancestor climb is bounded: the importing directory plus seven
  // ancestors (eight bases total), exactly as the driver searched.
  {
    const auto bound = root / "bound";
    const auto importer = bound / "a1" / "a2" / "a3" / "a4" / "a5" / "a6" /
                          "a7" / "a8";
    std::filesystem::create_directories(importer);
    touch(bound / "a1" / "at_edge.pit");
    touch(bound / "only_top.pit");
    const std::string_view edge[] = {"at_edge"};
    const auto at_edge = find_import_file(importer, edge, std::nullopt);
    CHERRY_CHECK(at_edge.has_value());
    if (at_edge)
      CHERRY_CHECK(*at_edge == bound / "a1" / "at_edge.pit");
    const std::string_view top[] = {"only_top"};
    CHERRY_CHECK(!find_import_file(importer, top, std::nullopt).has_value());
  }

  std::filesystem::remove_all(root, ec);

  return cherry_test::report("io-import-paths");
}

} // namespace

int main() {
  int failures = 0;
  failures += test_source_manager();
  failures += test_read_source_file();
  failures += test_import_paths();
  return failures == 0 ? 0 : 1;
}
