#include "support/test.hpp"

#include <orchard/cli/cli.hpp>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include <cerrno>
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

// cmd_lsp bypasses petal's streams: it calls pit::lsp::run(std::cin,
// std::cout, ...) directly (cli.cpp). invoke()'s fd 1/2 capture covers
// std::cout (the server flushes it after every message, lsp.cpp send()),
// so this variant additionally feeds fd 0 from a pipe pre-filled with
// the whole script. Scripts must stay far below the pipe capacity:
// both directions are drained only after the call returns.
int invoke_lsp(std::string_view script, std::ostringstream &out,
               std::ostringstream &err) {
  int fds_in[2] = {-1, -1};
  int fds_out[2] = {-1, -1};
  int fds_err[2] = {-1, -1};
  if (::pipe(fds_in) != 0 || ::pipe(fds_out) != 0 || ::pipe(fds_err) != 0)
    return 99;
  std::size_t written = 0;
  while (written < script.size()) {
    const ssize_t n =
        ::write(fds_in[1], script.data() + written, script.size() - written);
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0)
      return 99;
    written += static_cast<std::size_t>(n);
  }
  ::close(fds_in[1]);

  std::cout.flush();
  std::cerr.flush();
  std::fflush(stdout);
  std::fflush(stderr);
  const int saved_in = ::dup(STDIN_FILENO);
  const int saved_out = ::dup(STDOUT_FILENO);
  const int saved_err = ::dup(STDERR_FILENO);
  ::dup2(fds_in[0], STDIN_FILENO);
  ::dup2(fds_out[1], STDOUT_FILENO);
  ::dup2(fds_err[1], STDERR_FILENO);
  ::close(fds_in[0]);
  ::close(fds_out[1]);
  ::close(fds_err[1]);

  std::vector<const char *> argv = {"orchard", "lsp"};
  const int rc =
      orchard::cli::app::run(static_cast<int>(argv.size()), argv.data(), out,
                             err);

  std::cout.flush();
  std::cerr.flush();
  std::fflush(stdout);
  std::fflush(stderr);
  ::dup2(saved_in, STDIN_FILENO);
  ::dup2(saved_out, STDOUT_FILENO);
  ::dup2(saved_err, STDERR_FILENO);
  ::close(saved_in);
  ::close(saved_out);
  ::close(saved_err);
  std::cin.clear();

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

  // --dump-ast prints one `node N: <tag> main=<tok> '<spelling>'` line
  // per AST node (pit/driver/dump.cpp); the fixture's fn_decl node
  // carries the `main` name token.
  std::ostringstream out10, err10;
  CHERRY_CHECK(invoke(out10, err10,
                      {"orchard", "build", "--dump-ast", "--emit", "ir",
                       "--force", fixture_dir()}) == 0);
  CHERRY_CHECK(out10.str().find("fn_decl") != std::string::npos);
  CHERRY_CHECK(out10.str().find("'main'") != std::string::npos);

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
      {"empty-project", "@orchard\nproject = \"\";\nentry = \"main.pit\";\n", "project"},
      {"escape-project", "@orchard\nproject = \"../x\";\nentry = \"main.pit\";\n",
       "project"},
      {"abs-project", "@orchard\nproject = \"/tmp/abs\";\nentry = \"main.pit\";\n",
       "project"},
      {"empty-entry", "@orchard\nproject = \"s\";\nentry = \"\";\n", "entry"},
      {"escape-source-dir",
       "@orchard\nproject = \"s\";\nsource_dir = \"../\";\nentry = \"main.pit\";\n",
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
        "dir-entry", "@orchard\nproject = \"s\";\nentry = \"subdir\";\n");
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
        "empty-project-build", "@orchard\nproject = \"\";\nentry = \"main.pit\";\n");
    std::ostringstream out, err;
    CHERRY_CHECK(invoke(out, err, {"orchard", "build", root.string().c_str()}) ==
                 2);
    CHERRY_CHECK(err.str().find("project") != std::string::npos);
    CHERRY_CHECK(out.str().find("cannot load project") == std::string::npos);
  }

  return cherry_test::report("cli-manifest");
}

std::string read_prefix(const std::filesystem::path &path, std::size_t n) {
  std::ifstream in(path, std::ios::binary);
  std::string data(n, '\0');
  in.read(data.data(), static_cast<std::streamsize>(n));
  data.resize(static_cast<std::size_t>(in.gcount()));
  return data;
}

int test_freshness() {
  cherry_test::counter c;
  cherry_test::active = &c;

  const auto root = make_temp_project(
      "fresh1", "@orchard\nproject = \"freshapp\";\nentry = \"main.pit\";\n");
  const auto exe = root / "build" / "freshapp";
  const auto stamp = std::filesystem::path(exe.string() + ".stamp");
  const auto run_build = [&](std::initializer_list<const char *> args) {
    std::ostringstream out, err;
    const int rc = invoke(out, err, args);
    return std::pair{rc, out.str()};
  };
  const std::string root_str = root.string();

  auto [rc1, out1] = run_build({"orchard", "build", root_str.c_str()});
  CHERRY_CHECK(rc1 == 0);
  CHERRY_CHECK(out1.find("built") != std::string::npos);
  CHERRY_CHECK(std::filesystem::exists(exe));
  CHERRY_CHECK(std::filesystem::exists(stamp));

  // Unchanged inputs: up to date.
  auto [rc2, out2] = run_build({"orchard", "build", root_str.c_str()});
  CHERRY_CHECK(rc2 == 0);
  CHERRY_CHECK(out2.find("up to date") != std::string::npos);

  // A new source file is not in the stamp: rebuild.
  write_file(root / "src" / "extra.pit", "fn extra(): i32 { return 1; }\n");
  auto [rc3, out3] = run_build({"orchard", "build", root_str.c_str()});
  CHERRY_CHECK(rc3 == 0);
  CHERRY_CHECK(out3.find("built") != std::string::npos);

  // Deleting a stamped source forces a rebuild (never stale "up to date").
  std::error_code ec;
  std::filesystem::remove(root / "src" / "extra.pit", ec);
  auto [rc4, out4] = run_build({"orchard", "build", root_str.c_str()});
  CHERRY_CHECK(rc4 == 0);
  CHERRY_CHECK(out4.find("up to date") == std::string::npos);
  CHERRY_CHECK(out4.find("built") != std::string::npos);

  // Back to up to date once the stamp matches the current inputs.
  auto [rc5, out5] = run_build({"orchard", "build", root_str.c_str()});
  CHERRY_CHECK(rc5 == 0);
  CHERRY_CHECK(out5.find("up to date") != std::string::npos);

  // --opt is part of the freshness key.
  auto [rc6, out6] =
      run_build({"orchard", "build", "--opt", "2", root_str.c_str()});
  CHERRY_CHECK(rc6 == 0);
  CHERRY_CHECK(out6.find("built") != std::string::npos);
  auto [rc7, out7] =
      run_build({"orchard", "build", "--opt", "2", root_str.c_str()});
  CHERRY_CHECK(rc7 == 0);
  CHERRY_CHECK(out7.find("up to date") != std::string::npos);
  auto [rc8, out8] = run_build({"orchard", "build", root_str.c_str()});
  CHERRY_CHECK(rc8 == 0);
  CHERRY_CHECK(out8.find("built") != std::string::npos);

  // --std is part of the freshness key.
  const auto std_a = root / "stdA";
  const auto std_b = root / "stdB";
  std::filesystem::create_directories(std_a);
  std::filesystem::create_directories(std_b);
  const std::string std_a_str = std_a.string();
  const std::string std_b_str = std_b.string();
  auto [rc9, out9] =
      run_build({"orchard", "build", "--std", std_a_str.c_str(),
                 root_str.c_str()});
  CHERRY_CHECK(rc9 == 0);
  CHERRY_CHECK(out9.find("built") != std::string::npos);
  auto [rc10, out10] =
      run_build({"orchard", "build", "--std", std_a_str.c_str(),
                 root_str.c_str()});
  CHERRY_CHECK(rc10 == 0);
  CHERRY_CHECK(out10.find("up to date") != std::string::npos);
  auto [rc11, out11] =
      run_build({"orchard", "build", "--std", std_b_str.c_str(),
                 root_str.c_str()});
  CHERRY_CHECK(rc11 == 0);
  CHERRY_CHECK(out11.find("built") != std::string::npos);

  // --dump-ir sidecar: appended .ll name, regenerated when deleted.
  const auto sidecar = std::filesystem::path(exe.string() + ".ll");
  auto [rc12, out12] =
      run_build({"orchard", "build", "--std", std_b_str.c_str(),
                 "--dump-ir", root_str.c_str()});
  CHERRY_CHECK(rc12 == 0);
  CHERRY_CHECK(std::filesystem::exists(sidecar));
  auto [rc13, out13] =
      run_build({"orchard", "build", "--std", std_b_str.c_str(),
                 "--dump-ir", root_str.c_str()});
  CHERRY_CHECK(rc13 == 0);
  CHERRY_CHECK(out13.find("up to date") != std::string::npos);
  std::filesystem::remove(sidecar, ec);
  auto [rc14, out14] =
      run_build({"orchard", "build", "--std", std_b_str.c_str(),
                 "--dump-ir", root_str.c_str()});
  CHERRY_CHECK(rc14 == 0);
  CHERRY_CHECK(out14.find("built") != std::string::npos);
  CHERRY_CHECK(std::filesystem::exists(sidecar));

  return cherry_test::report("cli-freshness");
}

int test_artifact_naming() {
  cherry_test::counter c;
  cherry_test::active = &c;

  const auto root = make_temp_project(
      "naming1", "@orchard\nproject = \"nameapp\";\nentry = \"main.pit\";\n");
  const auto build_dir = root / "build";
  const std::string root_str = root.string();
  const auto build = [&](std::initializer_list<const char *> args) {
    std::ostringstream out, err;
    return invoke(out, err, args);
  };

  CHERRY_CHECK(build({"orchard", "build", "--emit", "obj", "--force",
                      root_str.c_str()}) == 0);
  const auto native_obj = build_dir / "nameapp.o";
  CHERRY_CHECK(std::filesystem::exists(native_obj));
  if (std::filesystem::exists(native_obj)) {
    const std::string magic = read_prefix(native_obj, 4);
    CHERRY_CHECK(magic.size() == 4 &&
                 static_cast<unsigned char>(magic[0]) == 0x7f &&
                 magic[1] == 'E');
  }

  CHERRY_CHECK(build({"orchard", "build", "--target", "wasm32", "--emit",
                      "obj", "--force", root_str.c_str()}) == 0);
  const auto wasm_obj = build_dir / "nameapp-wasm.o";
  CHERRY_CHECK(std::filesystem::exists(wasm_obj));
  if (std::filesystem::exists(wasm_obj)) {
    const std::string magic = read_prefix(wasm_obj, 4);
    CHERRY_CHECK(magic.size() == 4 && magic[0] == '\0' && magic[1] == 'a' &&
                 magic[2] == 's' && magic[3] == 'm');
  }
  // The native object was not clobbered by the wasm build.
  if (std::filesystem::exists(native_obj)) {
    const std::string magic = read_prefix(native_obj, 4);
    CHERRY_CHECK(magic.size() == 4 &&
                 static_cast<unsigned char>(magic[0]) == 0x7f);
  }

  CHERRY_CHECK(build({"orchard", "build", "--emit", "ir", "--force",
                      root_str.c_str()}) == 0);
  CHERRY_CHECK(std::filesystem::exists(build_dir / "nameapp.ll"));

  CHERRY_CHECK(build({"orchard", "build", "--target", "wasm32", "--emit",
                      "ir", "--force", root_str.c_str()}) == 0);
  const auto wasm_ll = build_dir / "nameapp-wasm.ll";
  CHERRY_CHECK(std::filesystem::exists(wasm_ll));
  if (std::filesystem::exists(wasm_ll)) {
    std::ifstream in(wasm_ll);
    std::string text{std::istreambuf_iterator<char>(in),
                     std::istreambuf_iterator<char>()};
    CHERRY_CHECK(text.find("wasm32") != std::string::npos);
  }

  return cherry_test::report("cli-naming");
}

int test_run_plumbing() {
  cherry_test::counter c;
  cherry_test::active = &c;

  // Non-zero child exit codes forward through `orchard run`.
  {
    const auto root = make_temp_project(
        "run42", "@orchard\nproject = \"runapp\";\nentry = \"main.pit\";\n");
    write_file(root / "src" / "main.pit",
               "fn main(): i32 { return 42; }\n");
    std::ostringstream out, err;
    CHERRY_CHECK(invoke(out, err, {"orchard", "run", root.string().c_str()}) ==
                 42);
  }

  // Signal death forwards as 128 + signo (SIGSEGV -> 139).
  {
    const auto root = make_temp_project(
        "runsegv", "@orchard\nproject = \"segvapp\";\nentry = \"main.pit\";\n");
    write_file(root / "src" / "main.pit",
               "extern fn raise(i32 sig): i32;\nfn main(): i32 { "
               "raise(11); return 0; }\n");
    std::ostringstream out, err;
    CHERRY_CHECK(invoke(out, err, {"orchard", "run", root.string().c_str()}) ==
                 139);
  }

  // Wasm programs importing unsupported host functions fail cleanly:
  // exit 2 with a stderr message, not a node stack trace.
  if (std::system("node --version >/dev/null 2>&1") == 0) {
    const auto root = make_temp_project(
        "runwlink", "@orchard\nproject = \"wlinkapp\";\nentry = \"main.pit\";\n");
    write_file(root / "src" / "main.pit",
               "extern fn malloc(i32 n): *u8;\nfn main(): i32 { *u8 p = "
               "malloc(4); return 0; }\n");
    std::ostringstream out, err;
    const int rc = invoke(out, err,
                          {"orchard", "run", "--target", "wasm32",
                           root.string().c_str()});
    CHERRY_CHECK(rc == 2);
    CHERRY_CHECK(err.str().find("cannot instantiate") != std::string::npos);
  }

  // Wasm main's non-zero exit forwards through the node shim
  // (`process.exitCode = rc & 0xff`). Linking a wasm exe needs
  // wasm-ld; skip cleanly where it (or node) is unavailable.
  if (std::system("node --version >/dev/null 2>&1") == 0 &&
      std::system("command -v wasm-ld >/dev/null 2>&1") == 0) {
    const auto root = make_temp_project(
        "runw42", "@orchard\nproject = \"w42app\";\nentry = \"main.pit\";\n");
    write_file(root / "src" / "main.pit",
               "fn main(): i32 { return 42; }\n");
    std::ostringstream out, err;
    CHERRY_CHECK(invoke(out, err,
                        {"orchard", "run", "--target", "wasm32",
                         root.string().c_str()}) == 42);
  }

  return cherry_test::report("cli-run-plumbing");
}

std::string read_all(const std::filesystem::path &path) {
  std::ifstream in(path, std::ios::binary);
  return std::string{std::istreambuf_iterator<char>(in),
                     std::istreambuf_iterator<char>()};
}

std::filesystem::path make_outside_dir(const char *name) {
  const auto dir =
      std::filesystem::temp_directory_path() / "cherry-cli-outside" / name;
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  std::filesystem::create_directories(dir);
  return dir;
}

int test_symlink_build_containment() {
  cherry_test::counter c;
  cherry_test::active = &c;

  std::error_code ec;

  // build/ symlinked outside the root with a pre-planted sentinel at the
  // artifact path: the build must fail and leave the sentinel unchanged.
  {
    const auto root = make_temp_project(
        "symlink-build",
        "@orchard\nproject = \"symlinkapp\";\nentry = \"main.pit\";\n");
    const auto outside = make_outside_dir("symlink-build-out");
    const auto sentinel = outside / "symlinkapp";
    write_file(sentinel, "SENTINEL\n");
    std::filesystem::create_directory_symlink(outside, root / "build", ec);
    CHERRY_CHECK(!ec);
    const std::string root_str = root.string();
    std::ostringstream out, err;
    CHERRY_CHECK(invoke(out, err, {"orchard", "build", root_str.c_str()}) ==
                 2);
    CHERRY_CHECK(read_all(sentinel) == "SENTINEL\n");
    CHERRY_CHECK(err.str().find("build") != std::string::npos);
  }

  // Final artifact component as a symlink to an outside sentinel file.
  {
    const auto root = make_temp_project(
        "symlink-output",
        "@orchard\nproject = \"outapp\";\nentry = \"main.pit\";\n");
    const auto outside = make_outside_dir("symlink-output-out");
    const auto sentinel = outside / "sentinel";
    write_file(sentinel, "SENTINEL\n");
    std::filesystem::create_directories(root / "build");
    std::filesystem::create_symlink(sentinel, root / "build" / "outapp", ec);
    CHERRY_CHECK(!ec);
    const std::string root_str = root.string();
    std::ostringstream out, err;
    CHERRY_CHECK(invoke(out, err, {"orchard", "build", root_str.c_str()}) ==
                 2);
    CHERRY_CHECK(read_all(sentinel) == "SENTINEL\n");
  }

  // Stamp path as a symlink to an outside sentinel file.
  {
    const auto root = make_temp_project(
        "symlink-stamp",
        "@orchard\nproject = \"stampapp\";\nentry = \"main.pit\";\n");
    const auto outside = make_outside_dir("symlink-stamp-out");
    const auto sentinel = outside / "sentinel";
    write_file(sentinel, "SENTINEL\n");
    std::filesystem::create_directories(root / "build");
    std::filesystem::create_symlink(sentinel,
                                    root / "build" / "stampapp.stamp", ec);
    CHERRY_CHECK(!ec);
    const std::string root_str = root.string();
    std::ostringstream out, err;
    CHERRY_CHECK(invoke(out, err, {"orchard", "build", root_str.c_str()}) ==
                 2);
    CHERRY_CHECK(read_all(sentinel) == "SENTINEL\n");
  }

  // A build/ symlink resolving inside the root still builds.
  {
    const auto root = make_temp_project(
        "symlink-inside-build",
        "@orchard\nproject = \"insideapp\";\nentry = \"main.pit\";\n");
    std::filesystem::create_directories(root / "build-real");
    std::filesystem::create_directory_symlink("build-real", root / "build",
                                              ec);
    CHERRY_CHECK(!ec);
    const std::string root_str = root.string();
    std::ostringstream out, err;
    CHERRY_CHECK(invoke(out, err, {"orchard", "build", root_str.c_str()}) ==
                 0);
    CHERRY_CHECK(std::filesystem::exists(root / "build-real" / "insideapp"));
  }

  return cherry_test::report("cli-symlink");
}

int test_lsp_cli() {
  cherry_test::counter c;
  cherry_test::active = &c;

  // Drive the real `orchard lsp` dispatch (cmd_lsp over std::cin/
  // std::cout) with a scripted initialize -> shutdown -> exit session.
  const auto frame = [](std::string_view body) {
    return "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" +
           std::string(body);
  };
  std::string script = frame(R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{}})");
  script += frame(R"({"jsonrpc":"2.0","id":2,"method":"shutdown","params":{}})");
  script += frame(R"({"jsonrpc":"2.0","method":"exit","params":{}})");

  std::ostringstream out, err;
  CHERRY_CHECK(invoke_lsp(script, out, err) == 0);
  CHERRY_CHECK(out.str().find("\"id\":1") != std::string::npos);
  CHERRY_CHECK(out.str().find("hoverProvider") != std::string::npos);
  CHERRY_CHECK(out.str().find("\"id\":2") != std::string::npos);

  return cherry_test::report("cli-lsp");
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
  failures += test_freshness();
  failures += test_artifact_naming();
  failures += test_run_plumbing();
  failures += test_symlink_build_containment();
  failures += test_lsp_cli();
  return failures == 0 ? 0 : 1;
}
