#include "support/test.hpp"

#include <orchard/project/project.hpp>

#include <filesystem>
#include <fstream>
#include <string>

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
    "@orchard\nproject = \"demo\";\nversion = \"0.1.0\";\nauthors = [\"Ada\"];\n"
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

  return cherry_test::report("project-valid");
}

int test_manifest_forms() {
  cherry_test::counter c;
  cherry_test::active = &c;

  // Singular author + defaulted version/source_dir.
  const auto root =
      make_project("singular", "@orchard\nproject = \"s\";\nentry = \"main.pit\";\n"
                               "author = \"Solo\";\n");
  orchard::project proj(root);
  CHERRY_CHECK(proj.scan().has_value());
  if (proj.scanned()) {
    CHERRY_CHECK(proj.manifest().version == "0.0.1");
    CHERRY_CHECK(proj.manifest().source_dir == "src");
    CHERRY_CHECK(proj.manifest().authors.size() == 1);
  }

  // Unknown keys are allowed (schema allow_unknown).
  const auto lenient = make_project(
      "lenient", "@orchard\nproject = \"s\";\nentry = \"main.pit\";\n"
                 "future_key = 42;\n");
  orchard::project lenient_proj(lenient);
  CHERRY_CHECK(lenient_proj.scan().has_value());

  // Missing entry is invalid.
  const auto bad =
      make_project("bad", "@orchard\nproject = \"s\";\n", true);
  orchard::project bad_proj(bad);
  const auto bad_res = bad_proj.scan();
  CHERRY_CHECK(!bad_res.has_value());
  CHERRY_CHECK(!bad_proj.scanned());
  if (!bad_res)
    CHERRY_CHECK(bad_res.error().kind ==
                 orchard::project_error::code::manifest_invalid);

  // Unparseable manifest.
  const auto broken =
      make_project("broken", "@orchard\nproject = ;\nentry = \"main.pit\";\n", true);
  orchard::project broken_proj(broken);
  const auto broken_res = broken_proj.scan();
  CHERRY_CHECK(!broken_res.has_value());
  if (!broken_res) {
    CHERRY_CHECK(broken_res.error().kind ==
                 orchard::project_error::code::manifest_parse_error);
    // The rendered diagnostic names the manifest file.
    CHERRY_CHECK(broken_res.error().message.find("build.orchard") !=
                 std::string::npos);
  }

  return cherry_test::report("project-manifest");
}

int test_directive_required() {
  cherry_test::counter c;
  cherry_test::active = &c;

  // No directive and no sibling build.schema.orchard: fail-closed.
  const auto no_directive = make_project(
      "no-directive", "project = \"s\";\nentry = \"main.pit\";\n", true);
  orchard::project proj(no_directive);
  const auto res = proj.scan();
  CHERRY_CHECK(!res.has_value());
  CHERRY_CHECK(!proj.scanned());
  if (!res)
    CHERRY_CHECK(res.error().kind ==
                 orchard::project_error::code::manifest_parse_error);

  // Unknown custom tag: the resolver declines it.
  const auto unknown_tag = make_project(
      "unknown-tag", "@frobnicate\nproject = \"s\";\nentry = \"main.pit\";\n",
      true);
  orchard::project tag_proj(unknown_tag);
  CHERRY_CHECK(!tag_proj.scan().has_value());
  CHERRY_CHECK(!tag_proj.scanned());

  // Empty project name violates the schema min_length constraint.
  const auto empty_name = make_project(
      "empty-name", "@orchard\nproject = \"\";\nentry = \"main.pit\";\n",
      true);
  orchard::project empty_proj(empty_name);
  const auto empty_res = empty_proj.scan();
  CHERRY_CHECK(!empty_res.has_value());
  if (!empty_res)
    CHERRY_CHECK(empty_res.error().kind ==
                 orchard::project_error::code::manifest_invalid);

  // Wrong-typed version violates the schema (previously a conversion error).
  const auto bad_version = make_project(
      "bad-version",
      "@orchard\nproject = \"s\";\nversion = 3;\nentry = \"main.pit\";\n",
      true);
  orchard::project version_proj(bad_version);
  const auto version_res = version_proj.scan();
  CHERRY_CHECK(!version_res.has_value());
  if (!version_res)
    CHERRY_CHECK(version_res.error().kind ==
                 orchard::project_error::code::manifest_invalid);

  return cherry_test::report("project-directive");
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
    CHERRY_CHECK(empty_res.error().kind ==
                 orchard::project_error::code::manifest_not_found);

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
      "bad-entry", "@orchard\nproject = \"s\";\nentry = \"nope.pit\";\n", true);
  orchard::project bad_entry_proj(bad_entry);
  const auto bad_entry_res = bad_entry_proj.scan();
  CHERRY_CHECK(!bad_entry_res.has_value());
  if (!bad_entry_res)
    CHERRY_CHECK(bad_entry_res.error().kind ==
                 orchard::project_error::code::entry_not_found);

  return cherry_test::report("project-layout");
}

void expect_scan_fail(const char *name, std::string_view manifest,
                      orchard::project_error::code kind,
                      std::string_view needle) {
  const auto root = make_project(name, manifest);
  orchard::project proj(root);
  const auto res = proj.scan();
  CHERRY_CHECK(!res.has_value());
  CHERRY_CHECK(!proj.scanned());
  if (!res) {
    CHERRY_CHECK(res.error().kind == kind);
    CHERRY_CHECK(!res.error().message.empty());
    CHERRY_CHECK(res.error().message.find(needle) != std::string::npos);
  }
}

int test_manifest_validation() {
  cherry_test::counter c;
  cherry_test::active = &c;

  using code = orchard::project_error::code;
  expect_scan_fail("empty-project",
                   "@orchard\nproject = \"\";\nentry = \"main.pit\";\n",
                   code::manifest_invalid, "project");
  expect_scan_fail("escape-project",
                   "@orchard\nproject = \"../x\";\nentry = \"main.pit\";\n",
                   code::manifest_invalid, "project");
  expect_scan_fail("abs-project",
                   "@orchard\nproject = \"/tmp/abs\";\nentry = \"main.pit\";\n",
                   code::manifest_invalid, "project");
  expect_scan_fail("slash-project",
                   "@orchard\nproject = \"sub/app\";\nentry = \"main.pit\";\n",
                   code::manifest_invalid, "project");
  expect_scan_fail("empty-entry",
                   "@orchard\nproject = \"s\";\nentry = \"\";\n",
                   code::manifest_invalid, "entry");
  expect_scan_fail("escape-entry",
                   "@orchard\nproject = \"s\";\nentry = \"../outside.pit\";\n",
                   code::manifest_invalid, "entry");
  expect_scan_fail("escape-source-dir",
                   "@orchard\nproject = \"s\";\nsource_dir = \"../\";\n"
                   "entry = \"main.pit\";\n",
                   code::manifest_invalid, "source_dir");
  expect_scan_fail("abs-source-dir",
                   "@orchard\nproject = \"s\";\nsource_dir = \"/tmp\";\n"
                   "entry = \"main.pit\";\n",
                   code::manifest_invalid, "source_dir");

  // Entry naming a directory is not a regular file.
  const auto dir_entry = make_project(
      "dir-entry", "@orchard\nproject = \"s\";\nentry = \"subdir\";\n");
  std::error_code ec;
  std::filesystem::create_directories(dir_entry / "src" / "subdir");
  orchard::project dir_proj(dir_entry);
  const auto dir_res = dir_proj.scan();
  CHERRY_CHECK(!dir_res.has_value());
  if (!dir_res) {
    CHERRY_CHECK(dir_res.error().kind == code::entry_not_found);
    CHERRY_CHECK(dir_res.error().message.find("regular file") !=
                 std::string::npos);
  }

  // Unknown keys stay allowed (forward compatibility).
  const auto unknown = make_project(
      "unknown-key",
      "@orchard\nproject = \"s\";\nentry = \"main.pit\";\nfuture_key = 1;\n");
  orchard::project unknown_proj(unknown);
  CHERRY_CHECK(unknown_proj.scan().has_value());

  return cherry_test::report("project-validation");
}

int test_rescan_state() {
  cherry_test::counter c;
  cherry_test::active = &c;

  const auto root = make_project("rescan", kValid);
  orchard::project proj(root);
  CHERRY_CHECK(proj.scan().has_value());
  CHERRY_CHECK(proj.scanned());

  // Break the manifest and rescan: stale scanned state must not survive.
  write_file(root / "build.orchard",
             "@orchard\nproject = \"\";\nentry = \"main.pit\";\n");
  CHERRY_CHECK(!proj.scan().has_value());
  CHERRY_CHECK(!proj.scanned());
  CHERRY_CHECK(proj.modules().empty());

  // Repair it and rescan: modules do not accumulate.
  write_file(root / "build.orchard", kValid);
  CHERRY_CHECK(proj.scan().has_value());
  CHERRY_CHECK(proj.scanned());
  CHERRY_CHECK(proj.modules().size() == 1);

  return cherry_test::report("project-rescan");
}

std::filesystem::path make_outside_dir(const char *name) {
  const auto dir =
      std::filesystem::temp_directory_path() / "cherry-proj-outside" / name;
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  std::filesystem::create_directories(dir);
  return dir;
}

int test_symlink_containment() {
  cherry_test::counter c;
  cherry_test::active = &c;

  using code = orchard::project_error::code;
  std::error_code ec;

  // src/ symlinked outside the root: canonical source_dir escapes.
  {
    const auto root = make_project("symlink-src", kValid);
    const auto outside = make_outside_dir("symlink-src-out");
    write_file(outside / "main.pit", "fn main(): void { return; }\n");
    std::filesystem::remove_all(root / "src", ec);
    std::filesystem::create_directory_symlink(outside, root / "src", ec);
    CHERRY_CHECK(!ec);
    orchard::project proj(root);
    const auto res = proj.scan();
    CHERRY_CHECK(!res.has_value());
    CHERRY_CHECK(!proj.scanned());
    if (!res) {
      CHERRY_CHECK(res.error().kind == code::manifest_invalid);
      CHERRY_CHECK(res.error().message.find("source_dir") !=
                   std::string::npos);
    }
  }

  // Entry file symlinked outside source_dir: canonical entry escapes.
  {
    const auto root = make_project("symlink-entry", kValid);
    const auto outside = make_outside_dir("symlink-entry-out");
    write_file(outside / "evil.pit", "fn main(): void { return; }\n");
    std::filesystem::remove(root / "src" / "main.pit", ec);
    std::filesystem::create_symlink(outside / "evil.pit",
                                    root / "src" / "main.pit", ec);
    CHERRY_CHECK(!ec);
    orchard::project proj(root);
    const auto res = proj.scan();
    CHERRY_CHECK(!res.has_value());
    CHERRY_CHECK(!proj.scanned());
    if (!res) {
      CHERRY_CHECK(res.error().kind == code::manifest_invalid);
      CHERRY_CHECK(res.error().message.find("entry") != std::string::npos);
    }
  }

  // A non-entry .pit symlink escaping source_dir is rejected during scan.
  {
    const auto root = make_project("symlink-file", kValid);
    const auto outside = make_outside_dir("symlink-file-out");
    write_file(outside / "evil.pit", "fn evil(): void { return; }\n");
    std::filesystem::create_symlink(outside / "evil.pit",
                                    root / "src" / "evil.pit", ec);
    CHERRY_CHECK(!ec);
    orchard::project proj(root);
    const auto res = proj.scan();
    CHERRY_CHECK(!res.has_value());
    CHERRY_CHECK(!proj.scanned());
    if (!res) {
      CHERRY_CHECK(res.error().kind == code::manifest_invalid);
      CHERRY_CHECK(res.error().message.find("evil.pit") !=
                   std::string::npos);
    }
  }

  // Legitimate in-tree symlinks (resolving inside the root) still scan:
  // a .pit link to a sibling file, an entry link inside source_dir, and
  // source_dir itself as a link to a directory inside the root.
  {
    const auto root = make_project("symlink-inside-file", kValid);
    std::filesystem::create_symlink(root / "src" / "main.pit",
                                    root / "src" / "linked.pit", ec);
    CHERRY_CHECK(!ec);
    orchard::project proj(root);
    CHERRY_CHECK(proj.scan().has_value());
  }
  {
    const auto root = make_project("symlink-inside-entry", kValid);
    write_file(root / "src" / "real_main.pit",
               "fn main(): void { return; }\n");
    std::filesystem::remove(root / "src" / "main.pit", ec);
    std::filesystem::create_symlink("real_main.pit",
                                    root / "src" / "main.pit", ec);
    CHERRY_CHECK(!ec);
    orchard::project proj(root);
    CHERRY_CHECK(proj.scan().has_value());
  }
  {
    const auto root = make_project("symlink-inside-src", kValid);
    std::filesystem::create_directories(root / "real_src");
    write_file(root / "real_src" / "main.pit",
               "fn main(): void { return; }\n");
    std::filesystem::remove_all(root / "src", ec);
    std::filesystem::create_directory_symlink("real_src", root / "src", ec);
    CHERRY_CHECK(!ec);
    orchard::project proj(root);
    CHERRY_CHECK(proj.scan().has_value());
  }

  return cherry_test::report("project-symlink");
}

} // namespace

int main() {
  int failures = 0;
  failures += test_scan_valid();
  failures += test_manifest_forms();
  failures += test_directive_required();
  failures += test_missing_layout();
  failures += test_manifest_validation();
  failures += test_rescan_state();
  failures += test_symlink_containment();
  return failures == 0 ? 0 : 1;
}
