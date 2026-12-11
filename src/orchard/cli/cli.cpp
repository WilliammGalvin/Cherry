#include <common/io/source_manager.hpp>
#include <orchard/cli/cli.hpp>
#include <orchard/project/project.hpp>
#include <pit/driver/driver.hpp>
#include <pit/lsp/lsp.hpp>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <cstdio>
#include <string>
#include <system_error>

#include <cerrno>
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

bool output_is_fresh(const project &proj,
                     const std::filesystem::path &output) {
  std::error_code ec;
  if (!std::filesystem::exists(output, ec))
    return false;
  const auto out_time = std::filesystem::last_write_time(output, ec);
  if (ec)
    return false;

  const auto newer_than_output =
      [&](const std::filesystem::path &p) -> bool {
    std::error_code pec;
    const auto t = std::filesystem::last_write_time(p, pec);
    return !pec && t > out_time;
  };

  if (newer_than_output(proj.manifest_path()))
    return false;
  for (const auto &mod : proj.modules()) {
    for (const auto &file : mod.files) {
      if (newer_than_output(file.path))
        return false;
    }
  }
  return true;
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

build_result do_build(const build_request &req) {
  const auto &root = req.root;
  const bool force = req.force;
  const auto tgt = req.target;
  project proj(root);
  if (auto res = proj.scan(); !res) {
    print_project_error(res.error());
    return {2, {}};
  }

  const auto out_dir = root / "build";
  std::error_code ec;
  std::filesystem::create_directories(out_dir, ec);
  auto output = out_dir / proj.manifest().project;
  if (tgt == pit::driver::build_target::wasm32 &&
      req.emit == pit::driver::emit_kind::exe)
    output += ".wasm";
  else if (req.emit == pit::driver::emit_kind::ir)
    output += ".ll";
  else if (req.emit == pit::driver::emit_kind::obj)
    output += ".o";

  if (!force && output_is_fresh(proj, output)) {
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
  if (result.ok())
    std::printf("built %s\n", output.string().c_str());
  return {result.exit_code(), output};
}

int exec_and_wait(const std::filesystem::path &exe) {
  const std::string path = exe.string();
  const pid_t pid = ::fork();
  if (pid < 0) {
    std::printf("error: cannot fork to run '%s'\n", path.c_str());
    return 2;
  }
  if (pid == 0) {
    ::execl(path.c_str(), path.c_str(), static_cast<char *>(nullptr));
    ::_exit(127); // execl failed
  }
  int status = 0;
  while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
  }
  if (WIFEXITED(status))
    return WEXITSTATUS(status);
  return 128;
}

// Default wasm host: bridges env.puts/env.putchar to stdout, calls the
// exported main, and exits with its return code. Written to a temp file so
// `run --target wasm32` needs no installed scripts — just node.
int run_wasm_with_node(const std::filesystem::path &wasm) {
  if (std::system("node --version >/dev/null 2>&1") != 0) {
    std::puts("error: node is required to run wasm targets");
    return 2;
  }

  static constexpr std::string_view shim = R"JS(import { readFile } from "node:fs/promises";
const bytes = await readFile(process.argv[2]);
let memory = null;
const readStr = (ptr) => {
  const view = new Uint8Array(memory.buffer);
  let out = "";
  for (let i = ptr; view[i] !== 0; i++) out += String.fromCharCode(view[i]);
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
      process.stdout.write(String.fromCharCode(c));
      return c;
    },
  },
};
const instance = new WebAssembly.Instance(new WebAssembly.Module(bytes), ns);
memory = instance.exports.memory;
if (typeof instance.exports.main !== "function") {
  process.stderr.write("error: wasm module has no exported main\n");
  process.exit(2);
}
const rc = instance.exports.main();
process.exitCode = rc & 0xff;
)JS";

  const auto shim_path = std::filesystem::temp_directory_path() /
                         ("cherry-run-" + std::to_string(::getpid()) + ".mjs");
  {
    std::error_code ec;
    std::ofstream out(shim_path, std::ios::binary | std::ios::trunc);
    if (!out) {
      std::puts("error: cannot write wasm runner");
      return 2;
    }
    out << shim;
    out.close();
    (void)ec;
  }

  const std::string wasm_path = wasm.string();
  const std::string shim_str = shim_path.string();
  const pid_t pid = ::fork();
  if (pid < 0) {
    std::puts("error: cannot fork to run node");
    return 2;
  }
  if (pid == 0) {
    ::execl("/usr/bin/env", "env", "node", shim_str.c_str(),
            wasm_path.c_str(), static_cast<char *>(nullptr));
    ::_exit(127); // execl failed
  }
  int status = 0;
  while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
  }
  std::error_code ec;
  std::filesystem::remove(shim_path, ec);
  if (WIFEXITED(status))
    return WEXITSTATUS(status);
  return 128;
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
