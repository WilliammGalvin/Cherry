// Stdlib parse gate: the exact src/**/*.pit inventory under the
// canonical std must lex and parse. Full-std sema/codegen to IR is a
// CI-only step (`orchard build --emit ir` on stdlib/pit/std, see
// .github/workflows/ci.yml); examples/hello_std is a runtime proof
// using imports + generics.

#include "support/test.hpp"

#include <common/io/source_manager.hpp>
#include <pit/lex/lexer.hpp>
#include <pit/parse/parser.hpp>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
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
  // Exact inventory: 34 files as of the remediation sync. Adding,
  // removing, or renaming a std module must update this list.
  static constexpr const char *kExpected[] = {
      "alloc/alloc.pit",       "alloc/arena.pit",   "alloc/fixed.pit",
      "alloc/heap.pit",        "collections/collections.pit",
      "collections/map.pit",   "collections/queue.pit",
      "collections/set.pit",   "collections/vector.pit",
      "core/char.pit",         "core/core.pit",     "core/error.pit",
      "core/math.pit",         "core/memory.pit",   "core/slice.pit",
      "io/file.pit",           "io/io.pit",         "io/log.pit",
      "io/print.pit",          "io/read.pit",       "io/stream.pit",
      "lib.pit",               "os/args.pit",       "os/env.pit",
      "os/fs.pit",             "os/os.pit",         "os/path.pit",
      "os/process.pit",        "os/rand.pit",       "os/time.pit",
      "sys/libc.pit",          "sys/sys.pit",       "text/string.pit",
      "text/text.pit",
  };
  const std::set<std::string> expected(std::begin(kExpected),
                                       std::end(kExpected));
  CHERRY_CHECK_MSG(pits.size() == expected.size(),
                   "std file count " + std::to_string(pits.size()) +
                       " != expected " + std::to_string(expected.size()));
  {
    std::set<std::string> found;
    for (const auto &p : pits) {
      std::error_code ec;
      const auto rel =
          std::filesystem::relative(p, root / "src", ec).generic_string();
      CHERRY_CHECK_MSG(!ec, p.string().c_str());
      found.insert(rel);
      CHERRY_CHECK_MSG(expected.contains(rel),
                       "unexpected std file: " + rel);
    }
    for (const auto &want : expected) {
      CHERRY_CHECK_MSG(found.contains(want), "missing std file: " + want);
    }
  }
  for (const auto &p : pits) {
    std::error_code ec;
    const auto n = std::filesystem::file_size(p, ec);
    CHERRY_CHECK_MSG(!ec && n > 0, p.string().c_str());
  }

  // Parse gate: every std file must lex + parse cleanly.
  for (const auto &p : pits) {
    common::io::source_manager sm;
    const auto id = sm.add_source(p);
    CHERRY_CHECK_MSG(id.has_value(), p.string().c_str());
    if (!id)
      continue;
    const auto info = sm.get_source(*id);
    pit::lex::lexer lx(*id, info);
    CHERRY_CHECK_MSG(static_cast<bool>(lx.lex()), p.string().c_str());
    pit::parse::parser pr(std::span<const common::lexing::token>(
        lx.tokens().data(), lx.tokens().size()));
    auto parsed = pr.parse();
    CHERRY_CHECK_MSG(parsed.has_value(), p.string().c_str());
  }

  return cherry_test::report("stdlib-inventory");
}

} // namespace

int main() {
  int failures = 0;
  failures += test_stdlib_inventory();
  return failures == 0 ? 0 : 1;
}
