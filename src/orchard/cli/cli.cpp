#include <common/io/source_manager.hpp>
#include <orchard/cli/cli.hpp>
#include <orchard/project/project.hpp>
#include <pit/driver/driver.hpp>
#include <pit/lsp/lsp.hpp>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <cstdio>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include <cerrno>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

namespace orchard::cli {

namespace {

std::filesystem::path project_dir(const petal::command_context &ctx) {
  const auto args = ctx.positionals();
  if (args.empty())
    return ".";
  return std::filesystem::path(args.front());
}

bool force_rebuild(const petal::command_context &ctx) {
  return ctx.flag("force");
}

// Project-load failures carry a rendered diagnostic (or a path:line
// message); they go to stderr, never stdout.
void print_project_error(const project_error &err) {
  std::fprintf(stderr, "error: %s", err.message.c_str());
  if (err.message.empty() || err.message.back() != '\n')
    std::fprintf(stderr, "\n");
}

std::optional<pit::driver::build_target>
parse_target(const petal::command_context &ctx) {
  const auto value = ctx.value("target");
  if (!value.has_value() || value->empty() || *value == "native")
    return pit::driver::build_target::native;
  if (*value == "wasm32")
    return pit::driver::build_target::wasm32;
  return std::nullopt;
}

std::optional<pit::driver::emit_kind>
parse_emit(const petal::command_context &ctx) {
  const auto value = ctx.value("emit");
  if (!value.has_value() || value->empty() || *value == "exe")
    return pit::driver::emit_kind::exe;
  if (*value == "obj")
    return pit::driver::emit_kind::obj;
  if (*value == "ir")
    return pit::driver::emit_kind::ir;
  return std::nullopt;
}

std::optional<pit::driver::optimization_level>
parse_opt(const petal::command_context &ctx) {
  const auto value = ctx.value("opt");
  if (!value.has_value() || value->empty() || *value == "0")
    return pit::driver::optimization_level::o0;
  if (*value == "1")
    return pit::driver::optimization_level::o1;
  if (*value == "2")
    return pit::driver::optimization_level::o2;
  if (*value == "3")
    return pit::driver::optimization_level::o3;
  return std::nullopt;
}

std::string target_name(pit::driver::build_target target) {
  return target == pit::driver::build_target::wasm32 ? "wasm32" : "native";
}

std::string emit_name(pit::driver::emit_kind emit) {
  switch (emit) {
  case pit::driver::emit_kind::exe:
    return "exe";
  case pit::driver::emit_kind::obj:
    return "obj";
  case pit::driver::emit_kind::ir:
    return "ir";
  }
  return "exe";
}

std::string normalized_path(const std::filesystem::path &p) {
  std::error_code ec;
  auto abs = std::filesystem::absolute(p, ec);
  if (ec)
    return p.lexically_normal().string();
  auto canon = std::filesystem::weakly_canonical(abs, ec);
  return ec ? abs.lexically_normal().string() : canon.string();
}

std::string normalized_std(const std::optional<std::filesystem::path> &std) {
  return std.has_value() ? normalized_path(*std) : std::string{};
}

// Component-wise `base` prefix test on lexically normal paths.
bool contained_in(const std::filesystem::path &path,
                  const std::filesystem::path &base) {
  auto pit = path.begin();
  for (auto bit = base.begin(); bit != base.end(); ++bit, ++pit) {
    if (pit == path.end() || *pit != *bit)
      return false;
  }
  return true;
}

// Canonicalize `p` resolving symlinks in every existing component
// (weakly_canonical, so a not-yet-existing tail under a symlinked parent
// still resolves through the link), plus a final-component symlink even
// when its target does not exist (which weakly_canonical leaves lexical).
// Symlinks resolving back inside the base stay allowed. Returns nullopt
// on resolution failure (loops, unreadable links); callers fail closed.
std::optional<std::filesystem::path>
resolve_path(const std::filesystem::path &p) {
  std::error_code ec;
  auto current = std::filesystem::absolute(p, ec);
  if (ec)
    return std::nullopt;
  bool settled = false;
  for (int hops = 0; hops < 40; ++hops) {
    ec.clear();
    const auto st = std::filesystem::symlink_status(current, ec);
    if (ec || st.type() != std::filesystem::file_type::symlink) {
      settled = true;
      break;
    }
    auto target = std::filesystem::read_symlink(current, ec);
    if (ec)
      return std::nullopt;
    current =
        target.is_absolute() ? target : current.parent_path() / target;
  }
  if (!settled)
    return std::nullopt;
  ec.clear();
  auto resolved = std::filesystem::weakly_canonical(current, ec);
  if (ec)
    return std::nullopt;
  return resolved.lexically_normal();
}

std::optional<std::filesystem::path>
canonical_existing(const std::filesystem::path &p) {
  std::error_code ec;
  auto canon = std::filesystem::canonical(p, ec);
  if (ec)
    return std::nullopt;
  return canon;
}

// True when a pre-existing path at `path` (whatever its type, including a
// broken symlink) resolves outside `canon_dir`. A missing path is fine:
// its parent directory has already been canonical-checked by the caller.
bool final_component_escapes(const std::filesystem::path &path,
                             const std::filesystem::path &canon_dir) {
  std::error_code ec;
  const auto st = std::filesystem::symlink_status(path, ec);
  if (ec || st.type() == std::filesystem::file_type::not_found)
    return false;
  const auto resolved = resolve_path(path);
  return !resolved || !contained_in(*resolved, canon_dir);
}

std::optional<long long> mtime_count(const std::filesystem::path &p) {
  std::error_code ec;
  const auto t = std::filesystem::last_write_time(p, ec);
  if (ec)
    return std::nullopt;
  return static_cast<long long>(t.time_since_epoch().count());
}

std::filesystem::path stamp_path_for(const std::filesystem::path &output) {
  return std::filesystem::path(output.string() + ".stamp");
}

std::filesystem::path sidecar_path_for(const std::filesystem::path &output) {
  return std::filesystem::path(output.string() + ".ll");
}

struct stamp_data {
  std::string target;
  std::string emit;
  long long opt{-1};
  std::string std_root;
  bool dump_ir{false};
  std::string sidecar;
  std::optional<std::pair<std::string, long long>> manifest;
  std::map<std::string, long long> inputs;
};

std::vector<std::string> split_tabs(const std::string &line) {
  std::vector<std::string> parts;
  std::size_t begin = 0;
  while (true) {
    const auto tab = line.find('\t', begin);
    if (tab == std::string::npos) {
      parts.push_back(line.substr(begin));
      break;
    }
    parts.push_back(line.substr(begin, tab - begin));
    begin = tab + 1;
  }
  return parts;
}

std::optional<long long> parse_count(const std::string &text) {
  try {
    std::size_t used = 0;
    const long long value = std::stoll(text, &used);
    if (used != text.size())
      return std::nullopt;
    return value;
  } catch (...) {
    return std::nullopt;
  }
}

bool parse_stamp(const std::filesystem::path &path, stamp_data &out) {
  std::ifstream in(path, std::ios::binary);
  if (!in)
    return false;
  std::string line;
  bool saw_header = false;
  while (std::getline(in, line)) {
    const auto parts = split_tabs(line);
    if (parts.empty())
      continue;
    const std::string &key = parts[0];
    if (key == "cherry-stamp") {
      saw_header = parts.size() >= 2 && parts[1] == "1";
    } else if (key == "target" && parts.size() == 2) {
      out.target = parts[1];
    } else if (key == "emit" && parts.size() == 2) {
      out.emit = parts[1];
    } else if (key == "opt" && parts.size() == 2) {
      const auto v = parse_count(parts[1]);
      if (!v)
        return false;
      out.opt = *v;
    } else if (key == "std" && parts.size() == 2) {
      out.std_root = parts[1];
    } else if (key == "dump_ir" && parts.size() == 2) {
      out.dump_ir = parts[1] == "1";
    } else if (key == "sidecar" && parts.size() == 2) {
      out.sidecar = parts[1];
    } else if (key == "manifest" && parts.size() == 3) {
      const auto v = parse_count(parts[2]);
      if (!v)
        return false;
      out.manifest = std::pair{parts[1], *v};
    } else if (key == "input" && parts.size() == 3) {
      const auto v = parse_count(parts[2]);
      if (!v)
        return false;
      out.inputs[parts[1]] = *v;
    }
  }
  return saw_header;
}

struct build_result {
  int exit_code;
  std::filesystem::path output;
};

struct build_request {
  std::filesystem::path root;
  std::optional<std::filesystem::path> std_root;
  bool force{false};
  pit::driver::build_target target{pit::driver::build_target::native};
  pit::driver::emit_kind emit{pit::driver::emit_kind::exe};
  pit::driver::optimization_level opt{pit::driver::optimization_level::o0};
  bool dump_tokens{false};
  bool dump_ast{false};
  bool dump_ir{false};
};

// Freshness is stamp-based: the stamp beside the artifact records the
// build flags and every compiled input (path + mtime), so opt/std
// changes, edited @imported files, and deleted sources all rebuild.
bool output_is_fresh(const project &proj,
                     const std::filesystem::path &output,
                     const build_request &req) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(output, ec))
    return false;
  stamp_data stamp;
  if (!parse_stamp(stamp_path_for(output), stamp))
    return false;
  if (stamp.target != target_name(req.target) ||
      stamp.emit != emit_name(req.emit) ||
      stamp.opt != static_cast<long long>(req.opt) ||
      stamp.std_root != normalized_std(req.std_root) ||
      stamp.dump_ir != req.dump_ir)
    return false;
  if (req.dump_ir && req.emit != pit::driver::emit_kind::ir) {
    if (stamp.sidecar != sidecar_path_for(output).string() ||
        !std::filesystem::is_regular_file(sidecar_path_for(output), ec))
      return false;
  }
  if (!stamp.manifest.has_value())
    return false;
  if (stamp.manifest->first != normalized_path(proj.manifest_path()))
    return false;
  const auto manifest_time =
      mtime_count(std::filesystem::path(stamp.manifest->first));
  if (!manifest_time.has_value() || *manifest_time != stamp.manifest->second)
    return false;

  // Every currently scanned input must be stamped with its current mtime.
  for (const auto &mod : proj.modules()) {
    for (const auto &file : mod.files) {
      const std::string key = normalized_path(file.path);
      const auto it = stamp.inputs.find(key);
      if (it == stamp.inputs.end())
        return false;
      const auto now = mtime_count(file.path);
      if (!now.has_value() || *now != it->second)
        return false;
    }
  }
  // Every stamped input (including @import-expanded files) must still
  // exist with its stamped mtime — this catches deleted sources.
  for (const auto &[path_text, count] : stamp.inputs) {
    const auto now = mtime_count(std::filesystem::path(path_text));
    if (!now.has_value() || *now != count)
      return false;
  }
  return true;
}

void write_stamp(const project &proj, const std::filesystem::path &output,
                 const build_request &req,
                 const std::vector<std::filesystem::path> &inputs) {
  const auto stamp = stamp_path_for(output);
  std::ostringstream content;
  content << "cherry-stamp\t1\n";
  content << "target\t" << target_name(req.target) << '\n';
  content << "emit\t" << emit_name(req.emit) << '\n';
  content << "opt\t" << static_cast<long long>(req.opt) << '\n';
  content << "std\t" << normalized_std(req.std_root) << '\n';
  content << "dump_ir\t" << (req.dump_ir ? 1 : 0) << '\n';
  content << "sidecar\t";
  if (req.dump_ir && req.emit != pit::driver::emit_kind::ir)
    content << sidecar_path_for(output).string();
  content << '\n';
  const std::string manifest_key = normalized_path(proj.manifest_path());
  if (const auto mt = mtime_count(proj.manifest_path()); mt.has_value())
    content << "manifest\t" << manifest_key << '\t' << *mt << '\n';
  std::set<std::string> seen;
  for (const auto &input : inputs) {
    const std::string key = normalized_path(input);
    if (!seen.insert(key).second)
      continue;
    if (const auto mt = mtime_count(input); mt.has_value())
      content << "input\t" << key << '\t' << *mt << '\n';
  }

  // Unique temp via O_EXCL (pid + counter): never follow a pre-planted
  // symlink at a predictable temp path.
  std::filesystem::path tmp;
  int fd = -1;
  {
    static int counter = 0;
    for (int attempt = 0; attempt < 1000 && fd < 0; ++attempt) {
      auto candidate = std::filesystem::path(
          stamp.string() + ".tmp-" +
          std::to_string(static_cast<long long>(::getpid())) + "-" +
          std::to_string(counter++));
      const int opened =
          ::open(candidate.c_str(), O_CREAT | O_EXCL | O_WRONLY, 0600);
      if (opened >= 0) {
        tmp = std::move(candidate);
        fd = opened;
      } else if (errno != EEXIST) {
        break;
      }
    }
  }
  if (fd < 0)
    return;
  const std::string text = content.str();
  std::size_t written = 0;
  bool ok = true;
  while (written < text.size()) {
    const ssize_t n =
        ::write(fd, text.data() + written, text.size() - written);
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0) {
      ok = false;
      break;
    }
    written += static_cast<std::size_t>(n);
  }
  ::close(fd);
  if (!ok) {
    std::error_code ec;
    std::filesystem::remove(tmp, ec);
    return;
  }
  std::error_code ec;
  std::filesystem::rename(tmp, stamp, ec);
  if (ec)
    std::filesystem::remove(tmp, ec);
}

build_result do_build(const build_request &req) {
  const auto &root = req.root;
  const bool force = req.force;
  const auto tgt = req.target;
  project proj(root);
  if (auto res = proj.scan(); !res) {
    print_project_error(res.error());
    return {2, {}};
  }

  // Symlink-aware containment for everything written under build/: a
  // pre-planted symlink must not redirect the artifact (or the stamp)
  // outside the project. Links resolving back inside stay allowed, and a
  // not-yet-existing build/ resolves through the canonical root.
  const auto canon_root = canonical_existing(root);
  if (!canon_root) {
    std::fprintf(stderr, "error: cannot resolve project root '%s'\n",
                 root.string().c_str());
    return {2, {}};
  }
  const auto out_dir = root / "build";
  {
    std::error_code ec;
    const auto st = std::filesystem::symlink_status(out_dir, ec);
    if (!ec && st.type() != std::filesystem::file_type::not_found) {
      const auto resolved = resolve_path(out_dir);
      if (!resolved || !contained_in(*resolved, *canon_root)) {
        std::fprintf(stderr,
                     "error: output directory '%s' escapes the project "
                     "root\n",
                     out_dir.string().c_str());
        return {2, {}};
      }
    }
  }
  std::error_code ec;
  std::filesystem::create_directories(out_dir, ec);
  if (ec || !std::filesystem::is_directory(out_dir, ec)) {
    std::fprintf(stderr, "error: cannot create output directory '%s'\n",
                 out_dir.string().c_str());
    return {2, {}};
  }
  const auto canon_build = canonical_existing(out_dir);
  if (!canon_build || !contained_in(*canon_build, *canon_root)) {
    std::fprintf(stderr,
                 "error: output directory '%s' escapes the project root\n",
                 out_dir.string().c_str());
    return {2, {}};
  }
  const auto output = pit::driver::artifact_path_for(
      out_dir / proj.manifest().project, tgt, req.emit);
  // Reject pre-existing final components (artifact, stamp, IR sidecar)
  // that resolve outside the canonical build directory before the driver
  // or the freshness check touches them.
  const auto check_final = [&](const std::filesystem::path &p) {
    if (!final_component_escapes(p, *canon_build))
      return true;
    std::fprintf(stderr,
                 "error: output path '%s' escapes the build directory\n",
                 p.string().c_str());
    return false;
  };
  if (!check_final(output) || !check_final(stamp_path_for(output)))
    return {2, {}};
  if (req.dump_ir && req.emit != pit::driver::emit_kind::ir &&
      !check_final(sidecar_path_for(output)))
    return {2, {}};

  if (!force && output_is_fresh(proj, output, req)) {
    std::printf("up to date: %s\n", output.string().c_str());
    return {0, output};
  }

  common::io::source_manager sm;
  pit::driver::compile_options opts;
  for (const auto &mod : proj.modules()) {
    for (const auto &file : mod.files)
      opts.input_paths.push_back(file.path);
  }
  opts.output_path = output;
  opts.std_root = req.std_root;
  opts.emit = req.emit;
  opts.opt_level = req.opt;
  opts.target = tgt;
  opts.dump_tokens = req.dump_tokens;
  opts.dump_ast = req.dump_ast;
  opts.dump_ir = req.dump_ir;

  const auto result = pit::driver::compile(opts, sm);
  if (result.ok()) {
    auto stamped_inputs = result.compiled_inputs;
    if (stamped_inputs.empty()) {
      for (const auto &mod : proj.modules())
        for (const auto &file : mod.files)
          stamped_inputs.push_back(file.path);
    }
    write_stamp(proj, output, req, stamped_inputs);
    std::printf("built %s\n", output.string().c_str());
  }
  return {result.exit_code(), output};
}

// Reap a child: normal exits forward their code, signal deaths become
// 128 + signo, and any non-EINTR wait failure is an error (never 0).
int wait_for_child(pid_t pid, const char *what) {
  int status = 0;
  while (true) {
    const pid_t reaped = ::waitpid(pid, &status, 0);
    if (reaped == pid)
      break;
    if (reaped < 0 && errno == EINTR)
      continue;
    std::fprintf(stderr, "error: cannot wait for %s\n", what);
    return 2;
  }
  if (WIFEXITED(status))
    return WEXITSTATUS(status);
  if (WIFSIGNALED(status))
    return 128 + WTERMSIG(status);
  return 2;
}

int exec_and_wait(const std::filesystem::path &exe) {
  const std::string path = exe.string();
  std::fflush(nullptr);
  const pid_t pid = ::fork();
  if (pid < 0) {
    std::fprintf(stderr, "error: cannot fork to run '%s'\n", path.c_str());
    return 2;
  }
  if (pid == 0) {
    ::execl(path.c_str(), path.c_str(), static_cast<char *>(nullptr));
    ::_exit(127); // execl failed
  }
  return wait_for_child(pid, "child process");
}

// Default wasm host: bridges env.puts/env.putchar to stdout, calls the
// exported main, and exits with its return code. Written to a temp file so
// `run --target wasm32` needs no installed scripts — just node.
int run_wasm_with_node(const std::filesystem::path &wasm) {
  if (std::system("node --version >/dev/null 2>&1") != 0) {
    std::fprintf(stderr, "error: node is required to run wasm targets\n");
    return 2;
  }

  static constexpr std::string_view shim = R"JS(import { readFile } from "node:fs/promises";
const bytes = await readFile(process.argv[2]);
let memory = null;
const readStr = (ptr) => {
  if (memory === null) return "";
  const view = new Uint8Array(memory.buffer);
  let out = "";
  for (let i = ptr; i >= 0 && i < view.length && view[i] !== 0; i++) out += String.fromCharCode(view[i]);
  return out;
};
const ns = {
  env: {
    puts: (ptr) => {
      const s = readStr(ptr);
      process.stdout.write(s + "\n");
      return s.length;
    },
    putchar: (c) => {
      const b = c & 0xff;
      process.stdout.write(String.fromCharCode(b));
      return b;
    },
  },
};
let instance;
try {
  instance = new WebAssembly.Instance(new WebAssembly.Module(bytes), ns);
} catch (e) {
  process.stderr.write("error: cannot instantiate wasm module: " + e.message + "\n");
  process.exit(2);
}
memory = instance.exports.memory;
if (typeof instance.exports.main !== "function") {
  process.stderr.write("error: wasm module has no exported main\n");
  process.exit(2);
}
const rc = instance.exports.main();
process.exitCode = rc & 0xff;
)JS";

  // Unique shim temp via O_EXCL (pid + counter): never follow a
  // pre-planted symlink at a predictable path.
  std::filesystem::path shim_path;
  int shim_fd = -1;
  {
    static int counter = 0;
    const auto dir = std::filesystem::temp_directory_path();
    for (int attempt = 0; attempt < 1000 && shim_fd < 0; ++attempt) {
      auto candidate =
          dir / ("cherry-run-" +
                 std::to_string(static_cast<long long>(::getpid())) + "-" +
                 std::to_string(counter++) + ".mjs");
      const int fd =
          ::open(candidate.c_str(), O_CREAT | O_EXCL | O_WRONLY, 0600);
      if (fd >= 0) {
        shim_path = std::move(candidate);
        shim_fd = fd;
      } else if (errno != EEXIST) {
        break;
      }
    }
  }
  if (shim_fd < 0) {
    std::fprintf(stderr, "error: cannot write wasm runner\n");
    return 2;
  }
  {
    std::size_t written = 0;
    bool ok = true;
    while (written < shim.size()) {
      const ssize_t n =
          ::write(shim_fd, shim.data() + written, shim.size() - written);
      if (n < 0 && errno == EINTR)
        continue;
      if (n <= 0) {
        ok = false;
        break;
      }
      written += static_cast<std::size_t>(n);
    }
    ::close(shim_fd);
    if (!ok) {
      std::error_code ec;
      std::filesystem::remove(shim_path, ec);
      std::fprintf(stderr, "error: cannot write wasm runner\n");
      return 2;
    }
  }

  const std::string wasm_path = wasm.string();
  const std::string shim_str = shim_path.string();
  std::fflush(nullptr);
  const pid_t pid = ::fork();
  if (pid < 0) {
    std::fprintf(stderr, "error: cannot fork to run node\n");
    std::error_code ec;
    std::filesystem::remove(shim_path, ec);
    return 2;
  }
  if (pid == 0) {
    ::execl("/usr/bin/env", "env", "node", shim_str.c_str(),
            wasm_path.c_str(), static_cast<char *>(nullptr));
    ::_exit(127); // execl failed
  }
  const int rc = wait_for_child(pid, "node process");
  std::error_code ec;
  std::filesystem::remove(shim_path, ec);
  return rc;
}

} // namespace

int cmd_check(const petal::command_context &ctx) {
  project proj(project_dir(ctx));
  if (auto res = proj.scan(); !res) {
    print_project_error(res.error());
    return 2;
  }

  std::printf("project: %s\n", proj.manifest().project.c_str());
  std::printf("version: %s\n", proj.manifest().version.c_str());
  std::printf("entry: %s\n", proj.manifest().entry.c_str());
  std::printf("source_dir: %s\n", proj.manifest().source_dir.c_str());
  std::printf("modules: %zu\n", proj.modules().size());
  for (const auto &mod : proj.modules())
    std::printf("  %s (%zu files)\n", mod.name.c_str(), mod.files.size());
  return 0;
}

int cmd_build(const petal::command_context &ctx) {
  build_request req;
  req.root = project_dir(ctx);
  req.force = force_rebuild(ctx);
  const auto tgt = parse_target(ctx);
  if (!tgt.has_value()) {
    std::fprintf(stderr, "error: unknown target '%s' (expected native or wasm32)\n",
                 std::string(ctx.value("target").value_or("")).c_str());
    return 2;
  }
  req.target = *tgt;
  const auto emit = parse_emit(ctx);
  if (!emit.has_value()) {
    std::fprintf(stderr, "error: unknown emit kind '%s' (expected exe, obj, or ir)\n",
                 std::string(ctx.value("emit").value_or("")).c_str());
    return 2;
  }
  req.emit = *emit;
  const auto opt = parse_opt(ctx);
  if (!opt.has_value()) {
    std::fprintf(stderr, "error: unknown opt level '%s' (expected 0-3)\n",
                 std::string(ctx.value("opt").value_or("")).c_str());
    return 2;
  }
  req.opt = *opt;
  req.dump_tokens = ctx.flag("dump-tokens");
  req.dump_ast = ctx.flag("dump-ast");
  req.dump_ir = ctx.flag("dump-ir");
  if (const auto std = ctx.value("std"); std.has_value() && !std->empty())
    req.std_root = std::filesystem::path(*std);
  const auto res = do_build(req);
  return res.exit_code;
}

int cmd_lsp(const petal::command_context &) {
  return pit::lsp::run(std::cin, std::cout, CHERRY_VERSION);
}

int cmd_run(const petal::command_context &ctx) {  const auto tgt = parse_target(ctx);
  if (!tgt.has_value()) {
    std::fprintf(stderr, "error: unknown target '%s' (expected native or wasm32)\n",
                 std::string(ctx.value("target").value_or("")).c_str());
    return 2;
  }
  build_request req;
  req.root = project_dir(ctx);
  req.force = force_rebuild(ctx);
  req.target = *tgt;
  if (const auto std = ctx.value("std"); std.has_value() && !std->empty())
    req.std_root = std::filesystem::path(*std);
  const auto built = do_build(req);
  if (built.exit_code != 0)
    return built.exit_code;
  if (*tgt == pit::driver::build_target::wasm32)
    return run_wasm_with_node(built.output);
  return exec_and_wait(built.output);
}

} // namespace orchard::cli
