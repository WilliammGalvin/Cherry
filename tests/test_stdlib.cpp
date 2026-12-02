// Stdlib inventory gate: passes now, becomes the parse gate once the
// language supports struct/impl/generics/?T/!T/try (see AGENTS.md).
// Lists every src/**/*.pit under the canonical std and checks it exists
// and is non-empty, so future parse work has a red-to-green target.

#include "support/test.hpp"

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#ifndef CHERRY_STDLIB_DIR
#error "CHERRY_STDLIB_DIR must be defined"
#endif

namespace {

int test_stdlib_inventory() {
  cherry_test::counter c;
  cherry_test::active = &c;

  const std::filesystem::path root{CHERRY_STDLIB_DIR};
  CHERRY_CHECK_MSG(std::filesystem::exists(root / "build.orchard"),
                   "std/build.orchard missing");
  CHERRY_CHECK_MSG(std::filesystem::exists(root / "src" / "lib.pit"),
                   "std/src/lib.pit missing");

  for (const char *mod : {"core", "alloc", "collections", "text", "io", "os",
                          "sys"}) {
    CHERRY_CHECK_MSG(std::filesystem::exists(root / "src" / mod),
                     mod);
  }

  std::vector<std::filesystem::path> pits;
  if (std::filesystem::exists(root / "src")) {
    for (const auto &ent :
         std::filesystem::recursive_directory_iterator(root / "src")) {
      if (ent.is_regular_file() && ent.path().extension() == ".pit")
        pits.push_back(ent.path());
    }
  }
  // 27 files as of the 1.0-par stdlib commit; bump when adding modules.
  CHERRY_CHECK_MSG(pits.size() >= 25,
                   std::to_string(pits.size()).c_str());
  for (const auto &p : pits) {
    std::error_code ec;
    const auto n = std::filesystem::file_size(p, ec);
    CHERRY_CHECK_MSG(!ec && n > 0, p.string().c_str());
  }

  return cherry_test::report("stdlib-inventory");
}

} // namespace

int main() {
  int failures = 0;
  failures += test_stdlib_inventory();
  return failures == 0 ? 0 : 1;
}
