#include "support/test.hpp"

#include <orchard/project/project.hpp>

#include <filesystem>
#include <fstream>

namespace {

void write_file(const std::filesystem::path &path, std::string_view text) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << text;
}

std::filesystem::path make_project(const char *name, std::string_view manifest,
                                   bool with_src = true) {
  const auto root =
      std::filesystem::temp_directory_path() / "cherry-proj" / name;
  std::error_code ec;
  std::filesystem::remove_all(root, ec);
  std::filesystem::create_directories(root / "src");
  write_file(root / "build.orchard", manifest);
  if (with_src)
    write_file(root / "src" / "main.pit", "fn main(): void { return; }\n");
  return root;
}

constexpr std::string_view kValid =
    "project = \"demo\";\nversion = \"0.1.0\";\nauthors = [\"Ada\"];\n"
    "source_dir = \"src\";\nentry = \"main.pit\";\n";

int test_scan_valid() {
  cherry_test::counter c;
  cherry_test::active = &c;

  const auto root = make_project("valid", kValid);
  orchard::project proj(root);
  CHERRY_CHECK(!proj.scanned());
  const auto res = proj.scan();
  CHERRY_CHECK(res.has_value());
  CHERRY_CHECK(proj.scanned());
  if (res) {
    CHERRY_CHECK(proj.manifest().project == "demo");
    CHERRY_CHECK(proj.manifest().entry == "main.pit");
    CHERRY_CHECK(proj.modules().size() == 1);
    CHERRY_CHECK(!proj.modules().empty() &&
                 !proj.modules()[0].files.empty());
  }

  cherry_test::active = nullptr;
  return cherry_test::report("project-valid");
}

int test_manifest_forms() {
  cherry_test::counter c;
  cherry_test::active = &c;

  // Singular author + defaulted version/source_dir.
  const auto root =
      make_project("singular", "project = \"s\";\nentry = \"main.pit\";\n"
                               "author = \"Solo\";\n");
  orchard::project proj(root);
  CHERRY_CHECK(proj.scan().has_value());
  if (proj.scanned()) {
    CHERRY_CHECK(proj.manifest().version == "0.0.1");
    CHERRY_CHECK(proj.manifest().source_dir == "src");
    CHERRY_CHECK(proj.manifest().authors.size() == 1);
  }

  // Missing entry is invalid.
  const auto bad =
      make_project("bad", "project = \"s\";\n", true);
  orchard::project bad_proj(bad);
  CHERRY_CHECK(!bad_proj.scan().has_value());
  CHERRY_CHECK(!bad_proj.scanned());

  // Unparseable manifest.
  const auto broken =
      make_project("broken", "project = ;\nentry = \"main.pit\";\n", true);
  orchard::project broken_proj(broken);
  CHERRY_CHECK(!broken_proj.scan().has_value());

  cherry_test::active = nullptr;
  return cherry_test::report("project-manifest");
}

int test_missing_layout() {  cherry_test::counter c;
  cherry_test::active = &c;

  // No manifest at all.
  const auto empty_root =
      std::filesystem::temp_directory_path() / "cherry-proj" / "empty";
  std::error_code ec;
  std::filesystem::remove_all(empty_root, ec);
  std::filesystem::create_directories(empty_root);
  orchard::project empty(empty_root);
  const auto empty_res = empty.scan();
  CHERRY_CHECK(!empty_res.has_value());
  if (!empty_res)
    CHERRY_CHECK(empty_res.error() == orchard::project_error::manifest_not_found);

  // Manifest present but src dir missing.
  const auto no_src = make_project("no-src", kValid, false);
  std::filesystem::remove_all(no_src / "src", ec);
  orchard::project no_src_proj(no_src);
  const auto no_src_res = no_src_proj.scan();
  CHERRY_CHECK(!no_src_res.has_value());

  // .orch extension is legacy and not discovered.
  const auto legacy = make_project("legacy", kValid, true);
  std::filesystem::rename(legacy / "build.orchard", legacy / "build.orch", ec);
  orchard::project legacy_proj(legacy);
  CHERRY_CHECK(!legacy_proj.scan().has_value());

  // Manifest entry pointing at a file that does not exist.
  const auto bad_entry = make_project(
      "bad-entry", "project = \"s\";\nentry = \"nope.pit\";\n", true);
  orchard::project bad_entry_proj(bad_entry);
  const auto bad_entry_res = bad_entry_proj.scan();
  CHERRY_CHECK(!bad_entry_res.has_value());
  if (!bad_entry_res)
    CHERRY_CHECK(bad_entry_res.error() == orchard::project_error::entry_not_found);

  cherry_test::active = nullptr;
  return cherry_test::report("project-layout");
}

} // namespace

int main() {
  int failures = 0;
  failures += test_scan_valid();
  failures += test_manifest_forms();
  failures += test_missing_layout();
  return failures == 0 ? 0 : 1;
}
