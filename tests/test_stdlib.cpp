// Stdlib parse gate: every src/**/*.pit under the canonical std must lex
// and parse. Sema/codegen for the full std is exercised via
// `orchard build stdlib/pit/std --emit ir` (see examples/hello_std for a
// runtime proof using imports + generics).

#include "support/test.hpp"

#include <common/io/source_manager.hpp>
#include <pit/lex/lexer.hpp>
#include <pit/parse/parser.hpp>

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
