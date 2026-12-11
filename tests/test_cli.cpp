#include "support/test.hpp"

#include <orchard/cli/cli.hpp>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

#include <cstdio>
#include <cstdlib>
#include <sys/wait.h>
#include <unistd.h>

namespace {

const char *fixture_dir() {
  static const std::string dir =
      (std::filesystem::path(__FILE__).parent_path().parent_path() /
       "examples" / "build_sys_test")
          .string();
  return dir.c_str();
}

// Handlers print directly to stdout/stderr (petal handlers receive no
// stream), so capture fds 1 and 2 around the call: fd 1 folds into
// `out`, fd 2 folds into `err` (after anything petal itself wrote).
int invoke(std::ostringstream &out, std::ostringstream &err,
           std::initializer_list<const char *> args) {
  int fds_out[2] = {-1, -1};
  int fds_err[2] = {-1, -1};
  if (::pipe(fds_out) != 0 || ::pipe(fds_err) != 0)
    return 99;
  std::fflush(stdout);
  std::fflush(stderr);
  const int saved_out = ::dup(STDOUT_FILENO);
  const int saved_err = ::dup(STDERR_FILENO);
  ::dup2(fds_out[1], STDOUT_FILENO);
  ::dup2(fds_err[1], STDERR_FILENO);
  ::close(fds_out[1]);
  ::close(fds_err[1]);

  std::vector<const char *> argv(args);
  const int rc = orchard::cli::app::run(static_cast<int>(argv.size()),
                                        argv.data(), out, err);

  std::fflush(stdout);
  std::fflush(stderr);
  ::dup2(saved_out, STDOUT_FILENO);
  ::dup2(saved_err, STDERR_FILENO);
  ::close(saved_out);
  ::close(saved_err);

  char buf[4096];
  ssize_t got = 0;
  while ((got = ::read(fds_out[0], buf, sizeof(buf))) > 0)
    out.write(buf, static_cast<std::streamsize>(got));
  ::close(fds_out[0]);
  while ((got = ::read(fds_err[0], buf, sizeof(buf))) > 0)
    err.write(buf, static_cast<std::streamsize>(got));
  ::close(fds_err[0]);
  return rc;
}

int test_help_and_version() {
  cherry_test::counter c;
  cherry_test::active = &c;

  std::ostringstream out, err;
  CHERRY_CHECK(invoke(out, err, {"orchard", "help"}) == 0);
  CHERRY_CHECK(out.str().find("check") != std::string::npos);
  CHERRY_CHECK(out.str().find("build") != std::string::npos);

  out.str("");
  out.clear();
  CHERRY_CHECK(invoke(out, err, {"orchard", "--help"}) == 0);

  out.str("");
  out.clear();
  CHERRY_CHECK(invoke(out, err, {"orchard", "check", "--help"}) == 0);

  out.str("");
  out.clear();
  CHERRY_CHECK(invoke(out, err, {"orchard", "--version"}) == 0);
  CHERRY_CHECK(out.str().find("0.1.0") != std::string::npos);

  return cherry_test::report("cli-help");
}

int test_unknown_command() {
  cherry_test::counter c;
  cherry_test::active = &c;

  std::ostringstream out, err;
  const int rc = invoke(out, err, {"orchard", "frobnicate"});
  CHERRY_CHECK(rc != 0);
  CHERRY_CHECK(err.str().find("unknown command") != std::string::npos);

  return cherry_test::report("cli-unknown");
}

int test_check_fixture() {
  cherry_test::counter c;
  cherry_test::active = &c;

  std::ostringstream out, err;
  CHERRY_CHECK(invoke(out, err, {"orchard", "check", fixture_dir()}) == 0);
  CHERRY_CHECK(out.str().find("HelloWorld") != std::string::npos);

  std::ostringstream out2, err2;
  CHERRY_CHECK(invoke(out2, err2, {"orchard", "check", "/definitely/missing"}) !=
               0);

  return cherry_test::report("cli-check");
}

int test_build_fixture() {
  cherry_test::counter c;
  cherry_test::active = &c;

  // Force a real compile, then prove the second build is a no-op.
  std::error_code ec;
  std::filesystem::remove_all(std::filesystem::path(fixture_dir()) / "build",
                              ec);

  std::ostringstream out, err;
  CHERRY_CHECK(invoke(out, err, {"orchard", "build", fixture_dir()}) == 0);
  CHERRY_CHECK(out.str().find("built") != std::string::npos);

  const auto exe = std::filesystem::path(fixture_dir()) / "build" / "HelloWorld";
  CHERRY_CHECK(std::filesystem::exists(exe));
  if (std::filesystem::exists(exe)) {
    const std::string cmd = "'" + exe.string() + "'";
    const int status = std::system(cmd.c_str());
    CHERRY_CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
  }

  std::ostringstream out2, err2;
  CHERRY_CHECK(invoke(out2, err2, {"orchard", "build", fixture_dir()}) == 0);
  CHERRY_CHECK(out2.str().find("up to date") != std::string::npos);

  std::ostringstream out3, err3;
  CHERRY_CHECK(invoke(out3, err3,
                      {"orchard", "build", "--force", fixture_dir()}) == 0);
  CHERRY_CHECK(out3.str().find("built") != std::string::npos);

  // Same project to wasm32: separate .wasm artifact next to the native exe.
  std::ostringstream out4, err4;
  CHERRY_CHECK(invoke(out4, err4,
                      {"orchard", "build", "--target", "wasm32",
                       fixture_dir()}) == 0);
  CHERRY_CHECK(std::filesystem::exists(std::filesystem::path(fixture_dir()) /
                                       "build" / "HelloWorld.wasm"));

  std::ostringstream out5, err5;
  CHERRY_CHECK(invoke(out5, err5,
                      {"orchard", "build", "--target", "wasm64",
                       fixture_dir()}) != 0);

  // Alternate emit kinds and optimization levels work.
  std::ostringstream out6, err6;
  CHERRY_CHECK(invoke(out6, err6,
                      {"orchard", "build", "--emit", "ir", "--force",
                       fixture_dir()}) == 0);
  CHERRY_CHECK(std::filesystem::exists(std::filesystem::path(fixture_dir()) /
                                       "build" / "HelloWorld.ll"));

  std::ostringstream out7, err7;
  CHERRY_CHECK(invoke(out7, err7,
                      {"orchard", "build", "--opt", "2", "--force",
                       fixture_dir()}) == 0);

  std::ostringstream out8, err8;
  CHERRY_CHECK(invoke(out8, err8,
                      {"orchard", "build", "--emit", "bogus", "--force",
                       fixture_dir()}) != 0);

  // Dump flags print to stdout.
  std::ostringstream out9, err9;
  CHERRY_CHECK(invoke(out9, err9,
                      {"orchard", "build", "--dump-tokens", "--emit", "ir",
                       "--force", fixture_dir()}) == 0);
  CHERRY_CHECK(out9.str().find("kw_func") != std::string::npos);

  return cherry_test::report("cli-build");
}

int test_run_fixture() {
  cherry_test::counter c;
  cherry_test::active = &c;

  std::ostringstream out, err;
  // Fixture main returns 0; run forwards the program's exit code.
  CHERRY_CHECK(invoke(out, err, {"orchard", "run", fixture_dir()}) == 0);

  std::ostringstream out2, err2;
  CHERRY_CHECK(invoke(out2, err2,
                      {"orchard", "run", "/definitely/missing"}) != 0);

  // run --target wasm32 executes under node and forwards the exit code.
  // Skip cleanly where node is unavailable.
  if (std::system("node --version >/dev/null 2>&1") == 0) {
    std::ostringstream out3, err3;
    CHERRY_CHECK(invoke(out3, err3,
                        {"orchard", "run", "--target", "wasm32",
                         fixture_dir()}) == 0);
  }

  return cherry_test::report("cli-run");
}

void write_file(const std::filesystem::path &path, std::string_view text) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << text;
}

std::filesystem::path make_temp_project(const char *name,
                                        std::string_view manifest) {
  const auto root =
      std::filesystem::temp_directory_path() / "cherry-cli" / name;
  std::error_code ec;
  std::filesystem::remove_all(root, ec);
  std::filesystem::create_directories(root / "src");
  write_file(root / "build.orchard", manifest);
  write_file(root / "src" / "main.pit", "fn main(): i32 { return 0; }\n");
  return root;
}

int test_manifest_diagnostics() {
  cherry_test::counter c;
  cherry_test::active = &c;

  struct case_t {
    const char *name;
    std::string_view manifest;
    const char *needle;
  };
  const case_t cases[] = {
      {"empty-project", "project = \"\";\nentry = \"main.pit\";\n", "project"},
      {"escape-project", "project = \"../x\";\nentry = \"main.pit\";\n",
       "project"},
      {"abs-project", "project = \"/tmp/abs\";\nentry = \"main.pit\";\n",
       "project"},
      {"empty-entry", "project = \"s\";\nentry = \"\";\n", "entry"},
      {"escape-source-dir",
       "project = \"s\";\nsource_dir = \"../\";\nentry = \"main.pit\";\n",
       "source_dir"},
  };
  for (const auto &tc : cases) {
    const auto root = make_temp_project(tc.name, tc.manifest);
    std::ostringstream out, err;
    CHERRY_CHECK(invoke(out, err, {"orchard", "check", root.string().c_str()}) ==
                 2);
    // Diagnostics go to stderr, never as the old stdout line.
    CHERRY_CHECK(err.str().find("error") != std::string::npos);
    CHERRY_CHECK(err.str().find(tc.needle) != std::string::npos);
    CHERRY_CHECK(err.str().find("build.orchard") != std::string::npos);
    CHERRY_CHECK(out.str().find("cannot load project") == std::string::npos);
    CHERRY_CHECK(out.str().find("error") == std::string::npos);
  }

  // Entry naming a directory: stderr diagnostic naming the entry path.
  {
    const auto root = make_temp_project(
        "dir-entry", "project = \"s\";\nentry = \"subdir\";\n");
    std::filesystem::create_directories(root / "src" / "subdir");
    std::ostringstream out, err;
    CHERRY_CHECK(invoke(out, err, {"orchard", "check", root.string().c_str()}) ==
                 2);
    CHERRY_CHECK(err.str().find("error") != std::string::npos);
    CHERRY_CHECK(err.str().find("subdir") != std::string::npos);
  }

  // Build reports the same class of failure on stderr with exit 2.
  {
    const auto root = make_temp_project(
        "empty-project-build", "project = \"\";\nentry = \"main.pit\";\n");
    std::ostringstream out, err;
    CHERRY_CHECK(invoke(out, err, {"orchard", "build", root.string().c_str()}) ==
                 2);
    CHERRY_CHECK(err.str().find("project") != std::string::npos);
    CHERRY_CHECK(out.str().find("cannot load project") == std::string::npos);
  }

  return cherry_test::report("cli-manifest");
}

} // namespace

int main() {
  int failures = 0;
  failures += test_help_and_version();
  failures += test_unknown_command();
  failures += test_check_fixture();
  failures += test_build_fixture();
  failures += test_run_fixture();
  failures += test_manifest_diagnostics();
  return failures == 0 ? 0 : 1;
}
